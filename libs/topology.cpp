#include "studio/services/topology.hpp"
#include "peer.hpp"
#include "studio/runtime/network.hpp"
#include <xlink/bindings/can/frame.h>
#include <xlink/codec/canonical.h>
#include <xlink/network/gateway.h>
#include <xlink/transport/budget.h>

namespace studio {
namespace {
void demand(bool ok, const char* message) {
    if (!ok)
        throw std::invalid_argument(message);
}
uint64_t integer(const Json& j, uint64_t max, uint64_t min = 1) {
    demand(j.is_number_unsigned() || (j.is_number_integer() && j.get<int64_t>() >= 0),
           "network unsigned integer required");
    auto n = j.get<uint64_t>();
    demand(n >= min && n <= max, "network integer outside supported range");
    return n;
}
uint16_t word(const Json& j) {
    return integer(j, UINT16_MAX);
}
uint32_t usec(const Json& j) {
    return integer(j, 1000000000);
}
StationId station(Address a) {
    return {a.domain, a.node};
}
StationId key(const Json& a) {
    demand(a.is_array() && a.size() == 2, "invalid network station");
    return {word(a.at(0)), word(a.at(1))};
}
Address endpoint(const NetworkPlan& p, const Json& a) {
    demand(a.is_array() && a.size() == 3, "invalid network endpoint");
    auto& s = p.stations.at({word(a.at(0)), word(a.at(1))});
    auto ep = word(a.at(2));
    demand(s.endpoints.contains(ep), "network endpoint not declared");
    return {s.id.second, ep, s.generation, s.id.first};
}
std::vector<uint16_t> sequence(const Json& list) {
    demand(list.is_array() && !list.empty() && list.size() <= 64, "invalid channel path");
    std::vector<uint16_t> result;
    for (auto& v : list)
        result.push_back(word(v));
    return result;
}
uint16_t record_size(uint8_t kind, uint16_t payload) {
    size_t size{};
    checked(xlink_canonical_size(kind, payload, &size), "network envelope size");
    demand(size <= 4096, "network record exceeds Host profile");
    return size;
}
Json hop_budget(const NetworkChannel& c, uint16_t size, uint32_t deadline) {
    demand(size <= c.max_record, "path record exceeds admitted CAN envelope");
    // Obtain the arbitration count from the actual SDK segment geometry.
    Bytes wire(size);
    std::array<uint8_t, 64> frame{};
    uint16_t pos{}, frames{};
    uint8_t mtu = c.fd ? 64 : 8;
    while (pos < size) {
        uint16_t next{};
        uint8_t n{};
        checked(xlink_transport_segment_encode(mtu, 0, wire.data(), size, pos, frame.data(), mtu,
                                               &n, &next),
                "network frame geometry");
        pos = next;
        ++frames;
    }
    xlink_transport_demand_t job{c.frame_us, deadline, deadline, frames};
    // queue_us is a declared whole-record bound for all arbitration/interference.
    xlink_transport_bounds_t bounds{0, 0, c.queue_us + c.process_us, 0};
    xlink_transport_response_t response{};
    checked(xlink_transport_admit(&job, &bounds, nullptr, 0, &response), "single hop deadline");
    return {{"channel", c.id},
            {"interface", c.interface},
            {"mapping_generation", c.generation},
            {"link_generation", c.link_generation},
            {"mode", c.fd ? "fd" : "classic"},
            {"max_record", c.max_record},
            {"frames", frames},
            {"queue_us", c.queue_us},
            {"wire_us", uint64_t(frames) * c.frame_us},
            {"process_us", c.process_us},
            {"bound_us", response.total_us}};
}
} // namespace
StationId NetworkChannel::other(StationId s) const {
    if (s == a)
        return b;
    if (s == b)
        return a;
    throw std::invalid_argument("disconnected network path");
}
Json NetworkPlan::path(uint16_t id) const {
    const auto& r = calls.at(id);
    auto analyze = [&](bool reverse) {
        const auto& walk = reverse ? r.feedback : r.forward;
        auto start = station(reverse ? r.target : r.source),
             finish = station(reverse ? r.source : r.target);
        auto current = start;
        std::set<StationId> visited{start};
        uint64_t total{};
        Json hops = Json::array();
        auto size = record_size(reverse ? XLINK_CANONICAL_RESPONSE : XLINK_CANONICAL_REQUEST,
                                reverse ? r.response_size : r.request_size);
        demand(walk.size() - 1 <= r.hop_limit, "insufficient hop limit for declared path");
        for (auto ch : walk) {
            auto& c = channels.at(ch);
            auto next = c.other(current);
            demand(visited.insert(next).second, "static route contains a loop");
            auto h = hop_budget(c, size, r.deadline_us);
            demand(h.at("bound_us").get<uint32_t>() < residence_us,
                   "hop bound exceeds network residence profile");
            h["from"] = current;
            h["to"] = next;
            h["forwarding_lease_us"] = r.lease_us;
            total += h.at("bound_us").get<uint32_t>();
            hops.push_back(std::move(h));
            current = next;
        }
        demand(current == finish, "path ends at wrong endpoint");
        return Json{{"hops", std::move(hops)}, {"bound_us", total}, {"record_bytes", size}};
    };
    auto forward = analyze(false), feedback = analyze(true);
    uint64_t total = forward.at("bound_us").get<uint64_t>() +
                     feedback.at("bound_us").get<uint64_t>() + r.handler_us;
    demand(total < r.deadline_us, "RPC forward, handler and feedback exceed strict deadline");
    return {{"service", id},
            {"name", r.name},
            {"origin", "deployment"},
            {"forward", std::move(forward)},
            {"feedback", std::move(feedback)},
            {"handler_us", r.handler_us},
            {"deadline_us", r.deadline_us},
            {"total_us", total},
            {"slack_us", r.deadline_us - total},
            {"hop_limit", r.hop_limit},
            {"traffic_class", "transactional"},
            {"protection", "trusted-link"}};
}
std::shared_ptr<const NetworkPlan> NetworkPlan::compile(const Deployment& d) {
    demand(!d.legacy_input, "network requires deployment format 2");
    auto p = std::make_shared<NetworkPlan>();
    auto& n = d.document.at("network");
    p->slots = integer(n.at("slots"), 32);
    p->seen = integer(n.at("seen"), 64);
    p->residence_us = usec(n.at("residence_us"));
    for (auto& dev : d.devices)
        for (auto& rt : dev.runtimes)
            for (auto& v : rt.nodes) {
                NetworkStation s{{v.domain, v.id},
                                 v.generation,
                                 dev.uid,
                                 rt.name,
                                 {rt.interfaces.begin(), rt.interfaces.end()},
                                 {v.endpoints.begin(), v.endpoints.end()}};
                p->stations.emplace(s.id, std::move(s));
            }
    std::set<std::pair<LinkId, uint32_t>> occupied, compact_keys;
    for (auto& b : d.bindings)
        if (b.mode == "compact")
            compact_keys.emplace(d.link(b.interface).id, b.can & 0x03ffffffu);
    for (auto& b : d.bindings)
        occupied.emplace(d.link(b.interface).id, b.can);
    for (auto& s : d.services) {
        occupied.emplace(d.link(s.interface).id, s.forward_can);
        occupied.emplace(d.link(s.interface).id, s.feedback_can);
    }
    auto& channels = n.at("channels");
    demand(channels.is_array() && !channels.empty() && channels.size() <= 128,
           "invalid network channel count");
    std::map<StationId, unsigned> degree;
    for (auto& j : channels) {
        NetworkChannel c;
        c.id = word(j.at("id"));
        c.interface = word(j.at("interface"));
        auto& link = d.link(c.interface);
        c.a = key(j.at("a"));
        c.b = key(j.at("b"));
        demand(c.a != c.b && c.a.first == c.b.first, "CAN adjacency must stay in one domain");
        for (auto s : {c.a, c.b})
            demand(p->stations.at(s).interfaces.contains(c.interface) && ++degree[s] <= 31,
                   "station interface not attached or link capacity exceeded");
        c.ab = integer(j.at("can_ab"), 0x1fffffff, 0);
        c.ba = integer(j.at("can_ba"), 0x1fffffff, 0);
        demand(!compact_keys.contains({link.id, c.ab & 0x03ffffffu}) &&
                   !compact_keys.contains({link.id, c.ba & 0x03ffffffu}),
               "network path aliases Compact mapping");
        demand(occupied.emplace(link.id, c.ab).second && occupied.emplace(link.id, c.ba).second,
               "physical CAN mapping collision");
        demand(j.at("requires") == Json::array({"trusted-link"}),
               "unsupported network protection contract");
        c.generation = integer(j.at("mapping_generation"), UINT64_MAX);
        c.link_generation = link.generation;
        c.fd = j.at("mode") == "fd";
        demand(c.fd || j.at("mode") == "classic", "invalid CAN mode");
        c.shared_bus = j.value("shared_bus", false);
        c.max_record = integer(j.at("max_record"), 4096);
        c.period_us = usec(j.at("record_period_us"));
        c.silence_us = usec(j.at("silence_us"));
        c.frame_us = usec(j.at("frame_us"));
        c.queue_us = integer(j.at("queue_us"), 1000000000, 0);
        c.process_us = integer(j.at("process_us"), 1000000000, 0);
        demand(p->channels.emplace(c.id, c).second, "duplicate network channel");
    }
    auto schema = [&](const Json& a) { return key(a); };
    auto& calls = n.at("rpc");
    demand(calls.is_array() && calls.size() <= 64, "invalid network rpc count");
    std::set<std::pair<Address, Address>> pairs;
    for (auto& j : calls) {
        demand(j.value("requires", Json::array({"trusted-link"})) == Json::array({"trusted-link"}),
               "unsupported routed protection contract");
        NetworkRpc r;
        r.id = word(j.at("id"));
        r.name = j.at("name");
        r.source = endpoint(*p, j.at("source"));
        r.target = endpoint(*p, j.at("target"));
        demand(!r.name.empty() && r.source.domain == r.target.domain &&
                   station(r.source) != station(r.target) &&
                   pairs.emplace(r.source, r.target).second,
               "ambiguous network RPC");
        r.request_schema = schema(j.at("request_schema"));
        r.response_schema = schema(j.at("response_schema"));
        r.request_size = d.schema(r.request_schema).size;
        r.response_size = d.schema(r.response_schema).size;
        r.hop_limit = integer(j.at("hop_limit"), 255, 0);
        r.deadline_us = usec(j.at("deadline_us"));
        r.handler_us = integer(j.at("handler_us"), 1000000000, 0);
        r.lease_us = integer(j.at("lease_us"), 1000000000, 0);
        r.forward = sequence(j.at("forward"));
        r.feedback = sequence(j.at("feedback"));
        demand(p->calls.emplace(r.id, r).second, "duplicate routed RPC");
        p->path(r.id);
    }
    auto& groups = n.at("groups");
    demand(groups.is_array() && groups.size() <= 32, "invalid multicast tree count");
    for (auto& j : groups) {
        demand(j.value("requires", Json::array({"trusted-link"})) == Json::array({"trusted-link"}),
               "unsupported multicast protection contract");
        NetworkGroup g;
        g.id = word(j.at("id"));
        g.address = word(j.at("address"));
        g.endpoint = word(j.at("endpoint"));
        g.source = endpoint(*p, j.at("source"));
        g.generation = integer(j.at("generation"), UINT64_MAX);
        g.max_payload = integer(j.at("max_payload"), 4000);
        g.hop_limit = integer(j.at("hop_limit"), 255, 0);
        g.tree = sequence(j.at("tree"));
        std::map<StationId, unsigned> depth{{station(g.source), 0}};
        for (auto id : g.tree) {
            auto& c = p->channels.at(id);
            demand(depth.contains(c.a) != depth.contains(c.b),
                   "multicast tree must be connected, ordered and acyclic");
            auto from = depth.contains(c.a) ? c.a : c.b;
            auto to = c.other(from);
            demand(depth.at(from) <= g.hop_limit &&
                       record_size(XLINK_CANONICAL_GROUP_SAMPLE, g.max_payload) <= c.max_record,
                   "multicast path exceeds profile");
            depth[to] = depth.at(from) + 1;
        }
        auto& subs = j.at("subscribers");
        demand(subs.is_array() && !subs.empty(), "empty multicast membership");
        for (auto& k : subs) {
            auto s = key(k);
            demand(depth.contains(s) && p->stations.at(s).endpoints.contains(g.endpoint) &&
                       g.subscribers.insert(s).second,
                   "invalid multicast subscriber");
        }
        demand(p->groups.emplace(g.id, std::move(g)).second, "duplicate multicast contract");
    }
    auto& proxies = n.at("gateways");
    demand(proxies.is_array() && proxies.size() <= 32, "invalid proxy rule count");
    std::vector<xlink_gateway_edge_t> edges;
    std::set<uint16_t> upstream, downstream;
    auto addr = [](Address a) { return xlink_gateway_address_t{a.domain, a.node, a.endpoint}; };
    for (auto& j : proxies) {
        ProxyRule g;
        g.upstream = word(j.at("upstream"));
        g.downstream = word(j.at("downstream"));
        g.rank = integer(j.at("rank"), 255);
        const auto& a = p->calls.at(g.upstream);
        const auto& b = p->calls.at(g.downstream);
        g.authorization = j.at("authorization");
        g.reply_reserve_us = usec(j.at("reply_reserve_us"));
        g.downstream_us = usec(j.at("downstream_us"));
        demand(!g.authorization.empty() && a.source.domain != b.source.domain &&
                   !p->stations.at(station(a.target)).device.empty() &&
                   p->stations.at(station(a.target)).device ==
                       p->stations.at(station(b.source)).device &&
                   a.request_schema == b.request_schema && a.response_schema == b.response_schema &&
                   upstream.insert(g.upstream).second && downstream.insert(g.downstream).second,
               "gateway identity, schema or authorization mismatch");
        demand(g.reply_reserve_us >= p->residence_us &&
                   g.reply_reserve_us >=
                       p->path(a.id).at("feedback").at("bound_us").get<uint64_t>() &&
                   g.downstream_us >= p->path(b.id).at("total_us").get<uint64_t>() &&
                   uint64_t(g.reply_reserve_us) + g.downstream_us < a.deadline_us,
               "gateway deadline reserve insufficient");
        edges.push_back({addr(a.target), addr(b.target), g.rank});
        p->proxies.push_back(g);
    }
    if (!edges.empty())
        checked(xlink_gateway_check_edges(edges.data(), edges.size()), "proxy graph");
    std::set<StationId> active;
    for (auto& [_, c] : p->channels) {
        active.insert(c.a);
        active.insert(c.b);
    }
    // Let the SDK validate all compiled flow, route, capacity and group tables
    // at project load. These temporary manifests have no active channel.
    for (auto id : active) {
        NetworkRouter checked_manifest(p, id, 0, {}, {});
    }
    return p;
}
Json NetworkPlan::snapshot() const {
    Json s = Json::array(), c = Json::array(), r = Json::array(), g = Json::array(),
         edges = Json::array();
    for (auto& [id, v] : stations)
        s.push_back({{"station", id},
                     {"generation", v.generation},
                     {"device", v.device},
                     {"runtime", v.runtime}});
    for (auto& [id, v] : channels)
        c.push_back({{"id", id},
                     {"interface", v.interface},
                     {"a", v.a},
                     {"b", v.b},
                     {"can_ab", v.ab},
                     {"can_ba", v.ba},
                     {"mode", v.fd ? "fd" : "classic"},
                     {"mapping_generation", v.generation}});
    for (auto& [id, v] : calls)
        r.push_back(path(id));
    for (auto& [id, v] : groups)
        g.push_back({{"id", id},
                     {"tree", v.tree},
                     {"generation", v.generation},
                     {"subscribers", v.subscribers}});
    for (auto& e : proxies)
        edges.push_back({{"upstream", e.upstream},
                         {"downstream", e.downstream},
                         {"rank", e.rank},
                         {"authorization", e.authorization}});
    return {{"origin", "deployment"}, {"stations", s}, {"channels", c}, {"rpc", r}, {"groups", g},
            {"gateways", edges}};
}
Json observed_network(const Path& capture, std::optional<uint64_t> through_us) {
    Replay replay(capture);
    const auto& d = replay.deployment();
    if (!d.network)
        throw std::invalid_argument("capture has no network deployment");
    const auto& source = replay.source();
    bool simulation = (source == "network-lab" || source == "virtual");
    std::map<std::pair<InterfaceId, uint32_t>, const NetworkChannel*> lookup;
    for (auto& [_, c] : d.network->channels) {
        lookup[{c.interface, c.ab}] = &c;
        lookup[{c.interface, c.ba}] = &c;
    }
    std::map<std::pair<InterfaceId, uint32_t>, Json> rows;
    uint64_t unmapped{}, local{}, gaps{};
    bool cutoff = false;
    while (auto frame = replay.next()) {
        if (through_us && frame->us > *through_us) {
            cutoff = true;
            break;
        }
        if (frame->flags & Gap) {
            gaps += frame->lost;
            continue;
        }
        if (frame->flags & (LocalTx | LocalEcho)) {
            ++local;
            continue;
        }
        if ((frame->flags & (Tick | RTR | Error)) || frame->media.index())
            continue;
        auto key = std::pair{frame->ingress.interface, frame->can};
        auto it = lookup.find(key);
        if (it == lookup.end() || frame->ingress.link_generation != it->second->link_generation ||
            !(frame->flags & Extended) || bool(frame->flags & FD) != it->second->fd) {
            ++unmapped;
            continue;
        }
        auto& c = *it->second;
        auto& row = rows[key];
        bool ab = frame->can == c.ab;
        if (row.is_null())
            row = {{"channel", c.id},
                   {"interface", c.interface},
                   {"can", frame->can},
                   {"link_generation", c.link_generation},
                   {"declared_source", ab ? c.a : c.b},
                   {"declared_neighbor", ab ? c.b : c.a},
                   {"first_record", frame->id},
                   {"frames", uint64_t(0)}};
        row["last_record"] = frame->id;
        row["frames"] = row.at("frames").get<uint64_t>() + 1;
    }
    Json observed = Json::array();
    for (auto& [_, r] : rows)
        observed.push_back(r);
    return {{"origin", simulation ? "simulation" : "raw-observation"},
            {"projection", "observed"},
            {"capture_session", replay.session_identity()},
            {"deployment_digest", content_digest(d.document)},
            {"channel_activity", observed},
            {"through_us", through_us ? Json(*through_us) : Json(nullptr)},
            {"stopped_at_cursor", cutoff},
            {"excluded_local_frames", local},
            {"unmapped", unmapped},
            {"capture_gap_frames", gaps},
            {"capture_complete", replay.info().complete},
            {"verified_topology", nullptr}};
}
Json compare_networks(const Deployment& old, const Deployment& next) {
    return {{"origin", "planned"},
            {"current_revision", old.revision},
            {"candidate_revision", next.revision},
            {"changes", Json::diff(old.document, next.document)}};
}
} // namespace studio
