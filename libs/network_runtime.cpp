#include "peer.hpp"
#include "studio/runtime/network.hpp"
#include <algorithm>
#include <deque>
#include <limits>
#include <xlink/bindings/can/network.h>
namespace studio {
namespace {
StationId station(Address a) {
    return {a.domain, a.node};
}
uint16_t envelope(uint8_t kind, uint16_t size) {
    size_t n{};
    checked(xlink_canonical_size(kind, size, &n), "routed record geometry");
    return uint16_t(n);
}
uint64_t after(uint64_t now, uint64_t delay) {
    return std::min(UINT64_MAX - now, delay) + now;
}
} // namespace
struct NetworkRouter::State {
    struct Lane {
        State& owner;
        const NetworkChannel& c;
        uint8_t index;
        StationId peer;
        xlink_transport_tx_t tx{};
        xlink_transport_rx_t rx{};
        xlink_transport_tx_lane_t output{};
        xlink_transport_rx_lane_t input{};
        xlink_transport_tx_slot_t pending{};
        xlink_transport_rx_slot_t assembly{};
        xlink_transport_tx_config_t tx_config{};
        xlink_transport_rx_config_t rx_config{};
        Bytes copied, assembled;
        std::array<uint8_t, 64> frame{};
        MonoTime deadline{}, retry{};
        uint64_t generation{}, accepted{}, received{};
        bool active{}, ever_bound{}, blocked{};
        Lane(State& s, const NetworkChannel& channel, uint8_t i)
            : owner(s), c(channel), index(i), peer(c.other(s.id)), copied(c.max_record),
              assembled(c.max_record), generation(c.generation) {
            auto mode =
                uint8_t(c.fd ? XLINK_TRANSPORT_SEGMENT_FD : XLINK_TRANSPORT_SEGMENT_CLASSIC);
            auto period = c.period_us;
            output = {s.id == c.a ? c.ab : c.ba,
                      c.generation,
                      c.max_record,
                      s.plan->residence_us,
                      s.plan->residence_us,
                      period,
                      2,
                      mode,
                      0};
            input = {s.id == c.a ? c.ba : c.ab,
                     peer.second,
                     c.id,
                     c.max_record,
                     mode,
                     s.plan->residence_us,
                     c.silence_us,
                     s.plan->residence_us,
                     uint32_t((999999ULL + period) / period),
                     2,
                     127};
            pending.copy_data = copied.data();
            pending.copy_capacity = c.max_record;
            assembly.data = assembled.data();
            assembly.capacity = c.max_record;
            tx_config = {&output, &pending, 1, 1, frame.data(), 64, clock, &owner, offer, this};
            rx_config = {&input, &assembly, xlink_network_can_accept, &owner.in, c.interface, 1, 1};
            checked(xlink_transport_rx_init(&rx, &rx_config), "router CAN RX");
            checked(xlink_transport_tx_init(&tx, &tx_config), "router CAN TX");
        }
        static xlink_transport_offer_t offer(void* ctx, const xlink_transport_frame_t* f,
                                             xlink_transport_ticket_t) noexcept try {
            auto& l = *static_cast<Lane*>(ctx);
            Frame raw;
            raw.ingress = {l.c.interface, l.c.link_generation};
            raw.can = f->can_id;
            raw.us = l.owner.now;
            raw.flags = f->flags;
            raw.size = f->size;
            raw.dlc = dlc_for_size(f->size);
            std::copy_n(f->data, f->size, raw.data.begin());
            auto rc = l.owner.offer(raw, l.deadline);
            if (rc == SubmitStatus::DriverAccepted) {
                ++l.accepted;
                return XLINK_TRANSPORT_COPIED;
            }
            if (rc == SubmitStatus::Busy) {
                l.blocked = true;
                l.retry = after(l.owner.now, 100);
                return XLINK_TRANSPORT_BUSY;
            }
            return XLINK_TRANSPORT_FAILED;
        } catch (...) {
            return XLINK_TRANSPORT_FAILED;
        }
        ~Lane() {
            if (active)
                xlink_transport_rx_close(&rx, input.can_id, generation);
            xlink_transport_rx_deinit(&rx);
            xlink_transport_tx_stop(&tx, 0, generation);
            size_t work{};
            xlink_transport_tx_step(&tx, 64, &work);
            xlink_transport_tx_deinit(&tx);
        }
    };
    std::shared_ptr<const NetworkPlan> plan;
    StationId id;
    MonoTime now, epoch;
    Offer offer;
    Adopt adopt;
    xlink_router_t router{};
    xlink_router_config_t cfg{};
    xlink_router_node_t node{};
    xlink_network_can_tx_t out{};
    xlink_network_can_rx_t in{};
    std::vector<std::unique_ptr<Lane>> lanes;
    std::vector<xlink_network_can_path_t> paths;
    std::vector<xlink_network_can_ingress_t> inputs;
    std::vector<xlink_router_link_t> links;
    std::vector<xlink_router_link_state_t> states;
    std::vector<xlink_router_flow_t> flows;
    std::vector<xlink_router_route_t> routes;
    std::vector<xlink_router_group_t> groups;
    std::vector<std::vector<xlink_router_branch_t>> branches;
    std::vector<xlink_router_slot_t> slots;
    std::vector<Bytes> buffers;
    std::vector<xlink_router_seen_t> seen;
    std::deque<Json> reports;
    uint64_t report_count{};
    static uint64_t clock(void* ctx) {
        return static_cast<State*>(ctx)->now;
    }
    void time(MonoTime t) {
        if (t < now)
            throw std::invalid_argument("network clock regressed");
        now = t;
    }
    void log(Json j) {
        j["time_us"] = now;
        j["sequence"] = ++report_count;
        if (reports.size() == 128)
            reports.pop_front();
        reports.push_back(std::move(j));
    }
    static void report(void* ctx, uint32_t flow, uint8_t link, uint16_t node,
                       xlink_status_t rc) noexcept try {
        auto& s = *static_cast<State*>(ctx);
        s.log(
            {{"flow", flow},
             {"channel", link == XLINK_ROUTER_LOCAL ? Json(nullptr) : Json(s.lanes.at(link)->c.id)},
             {"local_node", node},
             {"status", status_name(rc)}});
    } catch (...) {
    }
    static xlink_status_t local(void* ctx, const xlink_canonical_record_t* r, uint64_t t) noexcept
        try {
        auto& s = *static_cast<State*>(ctx);
        return s.adopt ? s.adopt(*r, t) : XLINK_DENIED;
    } catch (...) {
        return XLINK_IO;
    }
    static xlink_status_t send(void* ctx, const xlink_router_link_t* link, uint64_t gen,
                               const uint8_t* data, uint16_t size, uint64_t deadline) noexcept {
        auto& s = *static_cast<State*>(ctx);
        auto rc = xlink_network_can_send(&s.out, link, gen, data, size, deadline);
        if (rc == XLINK_OK)
            s.lanes[link - s.links.data()]->deadline =
                std::min(deadline, after(s.now, s.plan->residence_us));
        return rc;
    }
    Lane& lane(uint16_t ch) const {
        for (auto& l : lanes)
            if (l->c.id == ch)
                return *l;
        throw std::invalid_argument("channel outside local router");
    }
    uint8_t addFlow(Address src, uint16_t dst, uint16_t ep, uint8_t kind, uint32_t flow,
                    uint16_t size, uint16_t input) {
        if (flows.size() >= 255)
            throw std::invalid_argument("router flow limit");
        uint32_t ingress = input ? uint32_t(1) << lane(input).index : XLINK_ROUTER_LOCAL_ORIGIN;
        flows.push_back({src.generation, flow, ingress, plan->residence_us, src.node, src.endpoint,
                         dst, dst, ep, size, kind,
                         uint8_t(kind == XLINK_CANONICAL_GROUP_SAMPLE ? 1 : 2),
                         XLINK_TRANSPORT_TRUSTED_LINK});
        return uint8_t(flows.size() - 1);
    }
    void addPath(const NetworkRpc& rpc, bool reverse) {
        auto src = reverse ? rpc.target : rpc.source;
        auto dst = reverse ? rpc.source : rpc.target;
        auto& path = reverse ? rpc.feedback : rpc.forward;
        auto current = station(src);
        uint8_t kind = reverse ? XLINK_CANONICAL_RESPONSE : XLINK_CANONICAL_REQUEST;
        for (size_t i = 0; i <= path.size(); ++i) {
            if (current == id) {
                auto flow = addFlow(src, dst.node, dst.endpoint, kind, 2u * rpc.id + reverse,
                                    envelope(kind, reverse ? rpc.response_size : rpc.request_size),
                                    i ? path[i - 1] : 0);
                if (i < path.size()) {
                    if (routes.size() >= 255)
                        throw std::invalid_argument("router route capacity exceeded");
                    if (i && lane(path[i]).c.interface == lane(path[i - 1]).c.interface &&
                        !(lane(path[i]).c.shared_bus && lane(path[i - 1]).c.shared_bus))
                        throw std::invalid_argument(
                            "same-interface transit needs shared bus authorization");
                    routes.push_back({rpc.lease_us ? after(epoch, rpc.lease_us) : 0, dst.node,
                                      dst.node, 1, uint16_t(routes.size() + 1), flow,
                                      lane(path[i]).index});
                }
                return;
            }
            if (i < path.size())
                current = plan->channels.at(path[i]).other(current);
        }
    }
    void addGroup(const NetworkGroup& g) {
        std::map<StationId, uint16_t> reached{{station(g.source), 0}};
        std::vector<xlink_router_branch_t> next;
        for (auto ch : g.tree) {
            auto& c = plan->channels.at(ch);
            auto parent = reached.contains(c.a) ? c.a : c.b;
            reached.emplace(c.other(parent), ch);
            if (parent == id) {
                auto incoming = reached.at(id);
                if (incoming && lane(incoming).c.interface == c.interface &&
                    !(lane(incoming).c.shared_bus && c.shared_bus))
                    throw std::invalid_argument("multicast same-interface transit not admitted");
                next.push_back({0, lane(ch).index});
            }
        }
        if (!reached.contains(id))
            return;
        if (g.subscribers.contains(id))
            next.push_back({id.second, XLINK_ROUTER_LOCAL});
        if (next.empty())
            throw std::invalid_argument("multicast leaf has no subscriber");
        auto f = addFlow(g.source, g.address, g.endpoint, XLINK_CANONICAL_GROUP_SAMPLE,
                         0x10000000u + g.id, envelope(XLINK_CANONICAL_GROUP_SAMPLE, g.max_payload),
                         reached.at(id));
        auto& storage = branches.emplace_back(std::move(next));
        groups.push_back(
            {storage.data(), g.generation, plan->residence_us, f, uint8_t(storage.size())});
    }
    State(std::shared_ptr<const NetworkPlan> p, StationId who, MonoTime start, Offer o, Adopt a)
        : plan(std::move(p)), id(who), now(start), epoch(start), offer(std::move(o)),
          adopt(std::move(a)) {
        auto& station = plan->stations.at(id);
        node = {local, this, station.generation, id.second, true};
        uint16_t max_record{};
        for (auto& [key, c] : plan->channels) {
            if (c.a != id && c.b != id)
                continue;
            auto& l = *lanes.emplace_back(std::make_unique<Lane>(*this, c, lanes.size()));
            links.push_back({c.interface, l.peer.second, c.max_record, c.shared_bus, true});
            states.push_back({0, false});
            paths.push_back(
                {&l.tx, clock, this, plan->residence_us, c.interface, l.peer.second, 0});
            inputs.push_back({&l.input, c.generation, c.interface, l.index});
            max_record = std::max(max_record, c.max_record);
        }
        if (lanes.empty())
            throw std::invalid_argument("router has no network channels");
        out = {paths.data(), uint8_t(paths.size())};
        in = {&router, inputs.data(),          clock,
              this,    uint8_t(inputs.size()), XLINK_TRANSPORT_TRUSTED_LINK};
        for (auto& [_, r] : plan->calls) {
            addPath(r, false);
            addPath(r, true);
        }
        for (auto& [_, g] : plan->groups)
            addGroup(g);
        seen.resize(plan->seen);
        slots.resize(plan->slots);
        for (auto& slot : slots) {
            auto& b = buffers.emplace_back(max_record);
            slot.data = b.data();
            slot.capacity = max_record;
        }
        cfg = {links.data(),
               states.data(),
               &node,
               flows.data(),
               routes.data(),
               groups.data(),
               slots.data(),
               seen.data(),
               send,
               this,
               report,
               this,
               100,
               id.first,
               uint8_t(links.size()),
               1,
               uint8_t(flows.size()),
               uint8_t(routes.size()),
               uint8_t(groups.size()),
               uint8_t(slots.size()),
               uint8_t(seen.size())};
        checked(xlink_router_init(&router, &cfg, now), "assemble deployed router");
    }
    ~State() {
        if (router.config)
            xlink_router_stop(&router, now);
    }
};
NetworkRouter::NetworkRouter(std::shared_ptr<const NetworkPlan> p, StationId id, MonoTime now,
                             Offer o, Adopt a)
    : s_(std::make_unique<State>(std::move(p), id, now, std::move(o), std::move(a))) {}
NetworkRouter::~NetworkRouter() = default;
void NetworkRouter::bind(uint16_t ch, uint64_t gen, const xlink_transport_barrier_t& proof,
                         MonoTime now) {
    auto& s = *s_;
    s.time(now);
    auto& l = s.lane(ch);
    if (l.active || (l.ever_bound ? gen <= l.generation : gen != l.c.generation))
        throw std::invalid_argument("invalid channel activation");
    checked(xlink_transport_rx_bind(&l.rx, l.input.can_id, gen, &proof, now), "bind router CAN RX");
    if (l.ever_bound) {
        auto rc = xlink_transport_tx_rebind(&l.tx, 0, gen, &proof);
        if (rc != XLINK_OK) {
            xlink_transport_rx_close(&l.rx, l.input.can_id, gen);
            checked(rc, "rebind router TX");
        }
    }
    checked(xlink_router_set_link(&s.router, l.index, gen, true, now), "activate router channel");
    l.active = l.ever_bound = true;
    l.generation = gen;
    s.inputs[l.index].generation = gen;
}
void NetworkRouter::closeChannel(uint16_t ch, MonoTime now) {
    auto& s = *s_;
    s.time(now);
    auto& l = s.lane(ch);
    checked(xlink_router_set_link(&s.router, l.index, l.generation, false, now),
            "retire router channel");
    checked(xlink_transport_rx_close(&l.rx, l.input.can_id, l.generation), "retire router RX");
    checked(xlink_transport_tx_stop(&l.tx, 0, l.generation), "retire router TX");
    size_t work{};
    checked(xlink_transport_tx_step(&l.tx, 32, &work), "drain router TX");
    l.active = l.blocked = false;
}
xlink_status_t NetworkRouter::originate(const xlink_canonical_record_t& r, uint8_t hops,
                                        MonoTime deadline, MonoTime now) {
    auto& s = *s_;
    s.time(now);
    auto msg = r;
    msg.remaining_hops = hops;
    std::array<uint8_t, 4096> wire;
    size_t n{};
    auto rc = xlink_canonical_encode(&msg, wire.data(), wire.size(), &n);
    return rc == XLINK_OK ? xlink_router_ingress(&s.router, XLINK_ROUTER_LOCAL, 0, wire.data(), n,
                                                 deadline, now)
                          : rc;
}
xlink_status_t NetworkRouter::feed(const Frame& f, MonoTime now, bool& consumed) {
    auto& s = *s_;
    s.time(now);
    consumed = true;
    // SocketCAN also marks transmissions from other local sockets as local echo.
    // Only the deployed inbound ID on this interface may enter this RX lane.
    if (f.media.index() || f.size > 64 || !(f.flags & Extended) ||
        (f.flags & (LocalTx | RTR | Error | Gap | Tick)))
        return XLINK_DENIED;
    for (auto& l : s.lanes)
        if (l->c.interface == f.ingress.interface && l->input.can_id == f.can) {
            if (f.ingress.link_generation != l->c.link_generation)
                return XLINK_DENIED;
            xlink_transport_frame_t input{f.can, f.data.data(), f.size, uint8_t(f.flags & 15)};
            auto rc = xlink_transport_rx_feed(&l->rx, &input, now, &consumed);
            if (consumed)
                ++l->received;
            return rc;
        }
    return XLINK_NOT_FOUND;
}
void NetworkRouter::step(MonoTime now) {
    auto& s = *s_;
    s.time(now);
    size_t worked{};
    checked(xlink_router_step(&s.router, now, 32, &worked), "advance router");
    for (auto& l : s.lanes) {
        if (!l->active)
            continue;
        xlink_transport_rx_service(&l->rx, l->input.can_id, now);
        if (l->blocked && now >= l->retry) {
            xlink_transport_tx_writable(&l->tx, 0, l->generation);
            l->blocked = false;
        }
        checked(xlink_transport_tx_step(&l->tx, 32, &worked), "advance network CAN");
    }
}
std::optional<MonoTime> NetworkRouter::nextWake() const {
    auto& s = *s_;
    std::optional<MonoTime> wake;
    uint64_t t{};
    auto add = [&](MonoTime v) {
        if (!wake || v < *wake)
            wake = v;
    };
    if (xlink_router_next(&s.router, s.now, &t))
        add(t);
    for (auto& l : s.lanes)
        if (l->active) {
            if (xlink_transport_tx_next(&l->tx, s.now, &t))
                add(t);
            if (l->blocked)
                add(l->retry);
            uint32_t can{};
            if (xlink_transport_rx_next(&l->rx, s.now, &can, &t))
                add(t);
        }
    return wake;
}
Json NetworkRouter::snapshot() const {
    auto& s = *s_;
    Json links = Json::array();
    for (auto& l : s.lanes)
        links.push_back({{"channel", l->c.id},
                         {"active", l->active},
                         {"mapping_generation", l->generation},
                         {"frames_accepted", l->accepted},
                         {"frames_received", l->received}});
    return {{"origin", "local-runtime"},
            {"station", s.id},
            {"channels", links},
            {"report_count", s.report_count},
            {"recent", s.reports}};
}
} // namespace studio
