#include "live_network.hpp"
#include "peer.hpp"
#include <set>
namespace studio {
namespace {
StationId station(Address a) {
    return {a.domain, a.node};
}
} // namespace
LiveNetwork::LiveNetwork(const SessionConfig& cfg, const NetworkActivation& activation,
                         NetworkRouter::Offer offer,
                         std::map<NodeIdentity, xlink_messaging_identity_t>& identity,
                         std::map<std::string, uint64_t>& claims)
    : plan_(cfg.deployment.get().network), barrier_(transaction_now()) {
    if (!plan_ || !cfg.transactions || cfg.transactions->isolation_reference.empty())
        throw std::invalid_argument(
            "router requires deployed network, generation store and isolation reference");
    ready_ = barrier_ + plan_->residence_us;
    std::map<StationId, std::set<InterfaceId>> attached;
    for (auto& port : cfg.ports) {
        if (port.mode != PortMode::Participant)
            continue;
        auto id = *port.local_node;
        StationId k{id.domain, id.node};
        if (!plan_->stations.contains(k) || plan_->stations.at(k).generation != id.generation)
            throw std::invalid_argument("router identity does not match deployment");
        attached[k].insert(port.ingress.interface);
    }
    if (attached.empty())
        throw std::invalid_argument("router requires participant ports");
    for (auto& [id, ports] : attached) {
        auto& s = plan_->stations.at(id);
        auto owner = std::to_string(id.first) + "/" + std::to_string(id.second);
        claims["node/" + owner] = s.generation;
        auto router = std::make_unique<NetworkRouter>(
            plan_, id, barrier_, offer,
            [this, id](auto& r, auto now) { return adopt(id, r, now); });
        std::set<InterfaceId> expected;
        for (auto& [ch, c] : plan_->channels) {
            if (c.a != id && c.b != id)
                continue;
            expected.insert(c.interface);
            ingress_[c.interface] = router.get();
            for (auto can : {c.ab, c.ba})
                claims["mapping/" + owner + "/" +
                       std::to_string(cfg.deployment.get().link(c.interface).id) + "/" +
                       std::to_string(can)] = c.generation;
        }
        if (expected != ports)
            throw std::invalid_argument(
                "local router requires its complete set of participant interfaces");
        routers_[id] = std::move(router);
    }
    std::set<uint16_t> installed;
    for (auto& [service, r] : plan_->calls)
        for (bool incoming : {false, true}) {
            auto a = incoming ? r.target : r.source;
            auto id = station(a);
            if (!routers_.contains(id))
                continue;
            BusinessHandler handler;
            if (incoming && activation.handlers.contains(service)) {
                handler = activation.handlers.at(service);
                installed.insert(service);
            }
            auto send = [this, id, service, incoming](const xlink_canonical_record_t& msg,
                                                      uint64_t deadline) {
                if (!bound_)
                    return XLINK_BUSY;
                auto now = transaction_now();
                auto rc = routers_.at(id)->originate(msg, plan_->calls.at(service).hop_limit,
                                                     deadline, now);
                if (rc == XLINK_OK) {
                    if (messages_.size() == 128)
                        messages_.pop_front();
                    ++message_count_;
                    messages_.push_back(
                        {{"service", service},
                         {"domain", msg.domain},
                         {"source", msg.source},
                         {"target", msg.destination},
                         {"kind", incoming ? "response" : "request"},
                         {"requester_generation", msg.identity.rpc.requester_generation},
                         {"transaction_id", msg.identity.rpc.transaction_id},
                         {"message_id", msg.identity.rpc.message_id},
                         {"time_us", now}});
                }
                return rc;
            };
            legs_[{service, incoming}] = std::make_unique<RoutedEndpoint>(
                r, incoming, plan_->residence_us, identity[NodeIdentity::from(a)], send,
                std::move(handler));
        }
    if (installed.size() != activation.handlers.size())
        throw std::invalid_argument("routed handler outside local destination");
    if (activation.authorize) {
        std::vector<GatewayAttachment> rules;
        for (auto& rule : plan_->proxies) {
            auto in = legs_.find({rule.upstream, true});
            auto out = legs_.find({rule.downstream, false});
            if (in == legs_.end() && out == legs_.end())
                continue;
            if (in == legs_.end() || out == legs_.end() || installed.contains(rule.upstream))
                throw std::invalid_argument(
                    "proxy requires both domain identities with exclusive upstream handler");
            rules.push_back({rule.upstream, &in->second->sdk, &out->second->sdk,
                             &in->second->binding, &out->second->binding});
        }
        if (rules.empty())
            throw std::invalid_argument("no matching local gateway rule");
        gateway_ = std::make_unique<GatewayRuntime>(plan_, std::move(rules), transaction_now,
                                                    activation.authorize);
    }
    for (auto& [_, leg] : legs_)
        leg->start(transaction_now());
    if (gateway_)
        gateway_->start();
}
xlink_status_t LiveNetwork::adopt(StationId id, const xlink_canonical_record_t& r, uint64_t now) {
    if (r.kind == XLINK_CANONICAL_GROUP_SAMPLE) {
        for (auto& [_, g] : plan_->groups)
            if (g.subscribers.contains(id) && g.source.domain == r.domain &&
                g.source.node == r.source && g.source.endpoint == r.source_endpoint &&
                g.address == r.destination && g.endpoint == r.destination_endpoint &&
                r.payload_size <= g.max_payload) {
                ++group_count_;
                return XLINK_OK;
            }
        return XLINK_DENIED;
    }
    bool incoming = r.kind == XLINK_CANONICAL_REQUEST;
    for (auto& [k, e] : legs_)
        if (k.second == incoming && station(e->own) == id &&
            e->own.endpoint == r.destination_endpoint && e->remote.node == r.source &&
            e->remote.endpoint == r.source_endpoint)
            return e->ingress(r, now);
    return XLINK_DENIED;
}
void LiveNetwork::feed(const Frame& f) {
    if (!ingress_.contains(f.ingress.interface))
        return;
    auto& queue = backlog_[f.ingress.interface];
    if (queue.size() >= 128) {
        ++drops_;
        return;
    }
    queue.push_back(f);
    consume(f.ingress.interface);
}
void LiveNetwork::consume(InterfaceId id) {
    auto& queue = backlog_[id];
    for (unsigned i = 0; !queue.empty() && i < 32; ++i) {
        bool consumed{};
        auto rc = ingress_.at(id)->feed(queue.front(), transaction_now(), consumed);
        if (!consumed)
            break;
        if (rc != XLINK_OK && rc != XLINK_BUSY && rc != XLINK_NOT_FOUND && rc != XLINK_DUPLICATE)
            ++drops_;
        queue.pop_front();
    }
}
std::optional<MonoTime> LiveNetwork::step() {
    if (!bound_) {
        auto now = transaction_now();
        if (now < ready_)
            return ready_;
        for (auto& [id, r] : routers_)
            for (auto& [ch, c] : plan_->channels)
                if (c.a == id || c.b == id)
                    r->bind(ch, c.generation, {barrier_, true, true, true}, now);
        bound_ = true;
    }
    std::optional<MonoTime> wake;
    auto add = [&](std::optional<MonoTime> t) {
        if (t && (!wake || *t < *wake))
            wake = *t;
    };
    for (auto& [_, e] : legs_)
        e->step(transaction_now());
    if (gateway_)
        gateway_->step();
    for (auto& [_, r] : routers_)
        r->step(transaction_now());
    for (auto& [id, queue] : backlog_)
        if (!queue.empty()) {
            consume(id);
            if (!queue.empty())
                add(transaction_now() + 100);
        }
    for (auto& [_, r] : routers_)
        add(r->nextWake());
    for (auto& [_, e] : legs_)
        add(e->next(transaction_now()));
    if (gateway_)
        add(gateway_->nextWake());
    return wake;
}
Json LiveNetwork::submit(uint16_t service, const Bytes& data) {
    if (!bound_)
        throw std::runtime_error("router waiting for isolation");
    for (auto& g : plan_->proxies)
        if (gateway_ && g.downstream == service)
            throw std::runtime_error("outgoing service reserved for proxy");
    auto& e = *legs_.at({service, false});
    auto now = transaction_now();
    auto t = e.submit(data, now + e.rpc.deadline_us, now);
    return {{"service", service}, {"generation", t.generation}, {"message", t.id}};
}
Json LiveNetwork::publishGroup(uint16_t id, const Bytes& data) {
    auto& g = plan_->groups.at(id);
    auto origin = routers_.find(station(g.source));
    if (!bound_ || origin == routers_.end() || data.size() > g.max_payload)
        throw std::invalid_argument("group origin outside active participant contract");
    auto& last = group_sequences_[id];
    if (last == UINT32_MAX)
        throw std::overflow_error("group sample sequence exhausted");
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
    r.payload = data.data();
    r.payload_size = data.size();
    r.identity.sequence = last + 1;
    auto now = transaction_now();
    checked(origin->second->originate(r, g.hop_limit, now + plan_->residence_us, now),
            "local group admission");
    ++last;
    return {{"group", id},
            {"group_generation", g.generation},
            {"sequence", last},
            {"state", "locally_admitted"}};
}
Json LiveNetwork::snapshot() const {
    Json nodes = Json::array(), legs = Json::array();
    for (auto& [_, r] : routers_)
        nodes.push_back(r->snapshot());
    for (auto& [_, l] : legs_)
        legs.push_back(l->snapshot());
    return {{"origin", "local-runtime"},
            {"active", bound_},
            {"stations", nodes},
            {"rpc", legs},
            {"messages", messages_},
            {"message_count", message_count_},
            {"local_group_adoptions", group_count_},
            {"input_rejections", drops_},
            {"associations", gateway_ ? gateway_->associations() : Json::array()}};
}
void LiveNetwork::close() {
    if (gateway_) {
        for (unsigned i = 0; i < 4 && !gateway_->close(); ++i) {
            for (auto& [_, e] : legs_)
                e->step(transaction_now());
            gateway_->step();
        }
        if (!gateway_->close())
            throw std::runtime_error("gateway did not quiesce");
    }
    for (auto& [_, e] : legs_)
        e->stop(transaction_now());
    if (bound_)
        for (auto& [id, r] : routers_)
            for (auto& [ch, c] : plan_->channels)
                if (c.a == id || c.b == id)
                    r->closeChannel(ch, transaction_now());
    bound_ = false;
}
} // namespace studio
