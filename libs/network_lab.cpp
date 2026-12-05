#include "peer.hpp"
#include "routed_endpoint.hpp"
#include "studio/runtime/gateway.hpp"
#include "studio/runtime/network.hpp"
#include <algorithm>
#include <deque>

namespace studio {
namespace {
StationId key(Address a) {
    return {a.domain, a.node};
}
struct Flight {
    StationId target;
    Frame raw;
};
struct Lab {
    const Deployment& deployment;
    std::shared_ptr<const NetworkPlan> p;
    const NetworkExperiment& spec;
    Recorder* capture;
    MonoTime now{}, start{}, deadline{};
    uint64_t frames{}, delivered_frames{}, dropped{};
    std::map<std::pair<uint64_t, uint64_t>, Flight> wire;
    std::map<LinkId, uint64_t> free_at;
    std::map<StationId, xlink_messaging_identity_t> identities;
    std::map<StationId, std::unique_ptr<NetworkRouter>> routers;
    std::map<std::pair<uint16_t, bool>, std::unique_ptr<RoutedEndpoint>> legs;
    std::map<uint16_t, uint64_t> authorized_deadlines;
    std::map<StationId, unsigned> memberships;
    std::unique_ptr<GatewayRuntime> gateway;
    Json messages = Json::array();
    uint64_t message_count{};
    Lab(const Deployment& d, const NetworkExperiment& sp, Recorder* cap)
        : deployment(d), p(d.network), spec(sp), capture(cap) {
        if (!p || bool(sp.service) == bool(sp.group))
            throw std::invalid_argument("select one routed RPC or group");
        std::set<StationId> all;
        for (auto& [_, c] : p->channels) {
            all.insert(c.a);
            all.insert(c.b);
        }
        now = start = p->residence_us + 1;
        for (auto id : all) {
            auto offer = [this, id](const Frame& f, MonoTime expires) {
                if (wire.size() >= 1024)
                    return SubmitStatus::Busy;
                for (auto& [_, c] : p->channels) {
                    bool ab = id == c.a && f.can == c.ab, ba = id == c.b && f.can == c.ba;
                    if (f.ingress.interface != c.interface || !(ab || ba))
                        continue;
                    if (now >= expires)
                        return SubmitStatus::Expired;
                    auto& tail = free_at[deployment.link(c.interface).id];
                    auto arrival = std::max(tail, now) + c.frame_us;
                    auto raw = f;
                    raw.id = ++frames;
                    raw.us = arrival;
                    tail = arrival;
                    wire.emplace(std::pair{arrival, raw.id}, Flight{c.other(id), raw});
                    return SubmitStatus::DriverAccepted;
                }
                return SubmitStatus::Denied;
            };
            routers[id] = std::make_unique<NetworkRouter>(
                p, id, now, offer, [this, id](auto& r, auto) { return adopt(id, r); });
            for (auto& [ch, c] : p->channels)
                if (c.a == id || c.b == id)
                    routers[id]->bind(ch, c.generation, {0, true, true, true}, now);
        }
        for (auto& [id, r] : p->calls)
            for (bool incoming : {false, true}) {
                auto who = key(incoming ? r.target : r.source);
                auto send = [this, id, who, incoming](const xlink_canonical_record_t& msg,
                                                      uint64_t expires) {
                    auto rc =
                        routers.at(who)->originate(msg, p->calls.at(id).hop_limit, expires, now);
                    if (rc == XLINK_OK) {
                        ++message_count;
                        if (messages.size() < 128)
                            messages.push_back(
                                {{"service", id},
                                 {"domain", msg.domain},
                                 {"source", msg.source},
                                 {"target", msg.destination},
                                 {"kind", incoming ? "response" : "request"},
                                 {"message_id", msg.identity.rpc.message_id},
                                 {"transaction_id", msg.identity.rpc.transaction_id},
                                 {"requester_generation", msg.identity.rpc.requester_generation},
                                 {"time_us", now}});
                    }
                    return rc;
                };
                auto echo = [size = r.response_size](std::span<const uint8_t> input) {
                    Bytes data(input.begin(), input.end());
                    data.resize(size);
                    return BusinessReply{0, std::move(data)};
                };
                legs[{id, incoming}] = std::make_unique<RoutedEndpoint>(
                    r, incoming, p->residence_us, identities[who], send, echo, r.handler_us);
            }
        if (!p->proxies.empty()) {
            std::vector<GatewayAttachment> a;
            for (auto& g : p->proxies) {
                auto& in = *legs.at({g.upstream, true});
                auto& out = *legs.at({g.downstream, false});
                a.push_back({g.upstream, &in.sdk, &out.sdk, &in.binding, &out.binding});
            }
            gateway = std::make_unique<GatewayRuntime>(
                p, std::move(a), [this] { return now; },
                [this](const ProxyRule& policy, auto, std::span<const uint8_t>,
                       uint64_t) -> std::optional<uint64_t> {
                    auto it = authorized_deadlines.find(policy.upstream);
                    if (spec.authorization != policy.authorization ||
                        it == authorized_deadlines.end())
                        return {};
                    if (it->second > now + policy.reply_reserve_us)
                        authorized_deadlines.try_emplace(
                            policy.downstream, std::min(now + policy.downstream_us,
                                                        it->second - policy.reply_reserve_us));
                    return it->second;
                });
        }
        for (auto& [_, leg] : legs)
            leg->start(now);
        if (gateway)
            gateway->start();
    }
    xlink_status_t adopt(StationId id, const xlink_canonical_record_t& r) {
        if (r.kind == XLINK_CANONICAL_GROUP_SAMPLE) {
            if (!spec.group)
                return XLINK_DENIED;
            auto& g = p->groups.at(spec.group);
            if (!g.subscribers.contains(id) || r.destination != g.address ||
                r.payload_size > g.max_payload)
                return XLINK_DENIED;
            ++memberships[id];
            return XLINK_OK;
        }
        bool request = r.kind == XLINK_CANONICAL_REQUEST;
        if (!request && r.kind != XLINK_CANONICAL_RESPONSE)
            return XLINK_DENIED;
        for (auto& [k, e] : legs) {
            if (e->server != request || key(e->own) != id ||
                e->own.endpoint != r.destination_endpoint || e->remote.node != r.source ||
                e->remote.endpoint != r.source_endpoint)
                continue;
            if (request ? r.payload_size != e->rpc.request_size
                        : (!r.code && r.payload_size != e->rpc.response_size))
                return XLINK_DENIED;
            if (!request && k.first == spec.service && spec.drop_first_response && !dropped) {
                ++dropped;
                return XLINK_OK;
            }
            return e->ingress(r, now);
        }
        return XLINK_DENIED;
    }
    void pump() {
        while (!wire.empty() && wire.begin()->first.first <= now) {
            auto item = wire.extract(wire.begin());
            auto& f = item.mapped();
            bool consumed{};
            f.raw.id = ++delivered_frames;
            if (capture)
                capture->append(f.raw);
            auto rc = routers.at(f.target)->feed(f.raw, now, consumed);
            // The simulated CAN receiver cannot retain at driver level. SDK RX
            // retains complete records on BUSY; unconsumed physical frames are lost.
            if (!consumed || (rc != XLINK_OK && rc != XLINK_DUPLICATE && rc != XLINK_BUSY))
                ++rejected;
        }
        for (auto& [_, leg] : legs)
            leg->step(now);
        if (gateway)
            gateway->step();
        for (auto& [_, r] : routers)
            r->step(now);
    }
    uint64_t rejected{};
    Json run() {
        RoutedEndpoint* caller = nullptr;
        if (spec.service) {
            caller = legs.at({spec.service, false}).get();
            auto& rpc = caller->rpc;
            if (spec.payload.size() != rpc.request_size)
                throw std::invalid_argument("RPC input does not match schema size");
            deadline = now + rpc.deadline_us;
            authorized_deadlines[rpc.id] = deadline;
            caller->submit(spec.payload, deadline, now);
        } else {
            auto& g = p->groups.at(spec.group);
            if (spec.payload.size() > g.max_payload)
                throw std::invalid_argument("multicast payload too large");
            deadline = now + uint64_t(p->residence_us) * (g.tree.size() + 2);
            xlink_canonical_record_t r{};
            r.kind = XLINK_CANONICAL_GROUP_SAMPLE;
            r.traffic_class = 1;
            r.source_generation = g.source.generation;
            r.domain = g.source.domain;
            r.source = g.source.node;
            r.source_endpoint = g.source.endpoint;
            r.destination = g.address;
            r.destination_endpoint = g.endpoint;
            r.target_generation = g.generation;
            r.payload = spec.payload.data();
            r.payload_size = spec.payload.size();
            r.identity.sequence = 1;
            checked(routers.at(key(g.source))->originate(r, g.hop_limit, deadline, now),
                    "originate multicast sample");
        }
        bool finished = false;
        size_t steps{};
        for (; steps < 250000; ++steps) {
            pump();
            if (caller ? caller->completions != 0
                       : memberships.size() == p->groups.at(spec.group).subscribers.size()) {
                finished = true;
                break;
            }
            if (now >= deadline)
                break;
            // Ready local copies can require another owner iteration at this instant.
            uint64_t wake = deadline;
            for (auto& [_, r] : routers)
                if (auto t = r->nextWake())
                    wake = std::min(wake, *t);
            for (auto& [_, leg] : legs)
                if (auto t = leg->next(now))
                    wake = std::min(wake, *t);
            if (!wire.empty())
                wake = std::min(wake, wire.begin()->first.first);
            // Service and gateway work submitted by callbacks is deferred to the next step.
            now = std::min(deadline, std::max(now + 1, std::min(now + 100, wake)));
        }
        Json stations = Json::array(), servers = Json::array(), subs = Json::array();
        for (auto& [_, r] : routers)
            stations.push_back(r->snapshot());
        for (auto& [k, l] : legs)
            if (l->executions)
                servers.push_back({{"service", k.first}, {"executions", l->executions}});
        for (auto& [s, n] : memberships)
            subs.push_back({{"station", s}, {"delivered", n}});
        Json report = {
            {"origin", "simulation"},
            {"completed", finished && (!caller || (caller->status == XLINK_OK && !caller->code))},
            {"local_terminal", caller ? Json(caller->completions != 0) : Json(nullptr)},
            {"elapsed_us", now - start},
            {"frames", frames},
            {"rejected_frames", rejected},
            {"discarded_responses", dropped},
            {"steps", steps},
            {"messages", messages},
            {"message_count", message_count},
            {"stations", stations},
            {"handlers", servers},
            {"subscribers", subs},
            {"associations", gateway ? gateway->associations() : Json::array()}};
        if (caller) {
            report["local_status"] = status_name(caller->status);
            report["remote_outcome"] =
                !caller->completions || caller->status != XLINK_OK ? "unknown"
                : caller->code >= 0xf0 && caller->code <= 0xf5     ? "proxy_error"
                : caller->code ? "responding_endpoint_reported_failure"
                               : "reported_success";
            report["response_code"] =
                caller->status == XLINK_OK ? Json(caller->code) : Json(nullptr);
            report["response_hex"] = hex(caller->response.data(), caller->response.size());
        }
        return report;
    }
};
} // namespace
Json run_network_lab(const Deployment& d, const NetworkExperiment& spec, Recorder* capture) {
    return Lab(d, spec, capture).run();
}
} // namespace studio
