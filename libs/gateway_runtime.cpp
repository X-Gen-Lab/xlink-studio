#include "peer.hpp"
#include "studio/runtime/gateway.hpp"
#include <deque>

namespace studio {
struct GatewayRuntime::State {
    std::shared_ptr<const NetworkPlan> plan;
    std::function<uint64_t()> clock;
    ProxyAdmission authorize;
    xlink_gateway_t gateway{};
    std::vector<xlink_gateway_edge_t> edges;
    std::vector<xlink_gateway_rule_t> rules;
    std::vector<xlink_gateway_slot_t> slots;
    std::vector<Bytes> results;
    struct Context {
        State* owner;
        const ProxyRule* policy;
    };
    std::vector<Context> contexts;
    std::vector<GatewayAttachment> attached;
    xlink_gateway_config_t config{};
    std::deque<Json> history;
    std::vector<std::optional<std::pair<uint64_t, uint64_t>>> recorded;
    static uint64_t now(void* ctx) {
        return static_cast<State*>(ctx)->clock();
    }
    static xlink_status_t admit(void* ctx, xlink_delivery_token_t token, const uint8_t* data,
                                uint16_t size, uint64_t now, uint64_t* deadline) noexcept try {
        auto& c = *static_cast<Context*>(ctx);
        auto d = c.owner->authorize(*c.policy, token, {data, size}, now);
        if (!d || *d <= now)
            return XLINK_DENIED;
        *deadline = *d;
        return XLINK_OK;
    } catch (...) {
        return XLINK_DENIED;
    }
    void observe() {
        for (size_t i = 0; i < slots.size(); ++i) {
            auto& s = slots[i];
            if (!s.state) {
                recorded[i].reset();
                continue;
            }
            auto tag = std::pair{s.upstream.id, s.downstream.id};
            if (recorded[i] == tag)
                continue;
            recorded[i] = tag;
            auto& p = *static_cast<const Context*>(s.rule->context)->policy;
            if (history.size() == 128)
                history.pop_front();
            history.push_back({{"origin", "local-gateway-association"},
                               {"upstream_service", p.upstream},
                               {"upstream_generation", s.upstream.generation},
                               {"upstream_token", s.upstream.id},
                               {"downstream_service", p.downstream},
                               {"downstream_generation", s.downstream.generation},
                               {"downstream_token", s.downstream.id},
                               {"downstream_deadline_us", s.downstream_deadline_us},
                               {"upstream_result_deadline_us", s.result_deadline_us},
                               {"observed_us", clock()}});
        }
    }
};
GatewayRuntime::GatewayRuntime(std::shared_ptr<const NetworkPlan> plan,
                               std::vector<GatewayAttachment> attachments,
                               std::function<uint64_t()> clock, ProxyAdmission authorize)
    : s_(std::make_unique<State>()) {
    auto& s = *s_;
    if (!plan || attachments.empty() || !clock || !authorize)
        throw std::invalid_argument("gateway needs installed rules, clock and policy");
    s.plan = std::move(plan);
    s.clock = std::move(clock);
    s.authorize = std::move(authorize);
    s.attached = std::move(attachments);
    auto addr = [](Address a) { return xlink_gateway_address_t{a.domain, a.node, a.endpoint}; };
    for (auto& p : s.plan->proxies)
        s.edges.push_back({addr(s.plan->calls.at(p.upstream).target),
                           addr(s.plan->calls.at(p.downstream).target), p.rank});
    s.contexts.reserve(s.attached.size());
    s.rules.reserve(s.attached.size());
    for (auto& a : s.attached) {
        auto& policies = s.plan->proxies;
        auto it = std::find_if(policies.begin(), policies.end(),
                               [&](const auto& r) { return r.upstream == a.upstream_service; });
        if (it == policies.end() || !a.upstream || !a.downstream || !a.incoming || !a.outgoing)
            throw std::invalid_argument("gateway attachment mismatch");
        auto& ctx = s.contexts.emplace_back(State::Context{&s, &*it});
        s.rules.push_back({&s.gateway, a.upstream, a.downstream, State::admit, &ctx,
                           it->downstream_us, it->reply_reserve_us, a.incoming_index,
                           a.outgoing_index, uint8_t(it - policies.begin())});
        auto& b = s.results.emplace_back(s.plan->calls.at(it->downstream).response_size);
        s.slots.push_back({b.data(), uint16_t(b.size())});
    }
    s.recorded.resize(s.slots.size());
    s.config = {
        s.edges.data(),          s.rules.data(),          s.slots.data(),         State::now, &s,
        uint8_t(s.edges.size()), uint8_t(s.rules.size()), uint8_t(s.slots.size())};
    for (size_t i = 0; i < s.rules.size(); ++i) {
        s.attached[i].incoming->receive = xlink_gateway_receive;
        s.attached[i].incoming->context = &s.rules[i];
        s.attached[i].outgoing->complete = xlink_gateway_complete;
        s.attached[i].outgoing->context = &s.rules[i];
    }
}
void GatewayRuntime::start() {
    checked(xlink_gateway_init(&s_->gateway, &s_->config), "activate local proxy");
}
void GatewayRuntime::step() {
    s_->observe();
    size_t work{};
    checked(xlink_gateway_step(&s_->gateway, s_->slots.size(), &work), "advance local proxy");
}
bool GatewayRuntime::close() {
    if (!s_->gateway.config)
        return true;
    s_->observe();
    auto rc = xlink_gateway_close(&s_->gateway);
    if (rc == XLINK_BUSY)
        return false;
    checked(rc, "close local proxy");
    return true;
}
GatewayRuntime::~GatewayRuntime() {
    // During teardown close cancels downstream waits; SDK cancel synchronously
    // latches their terminal result. Resolve the bounded ready slots before unbinding.
    if (s_->gateway.config) {
        xlink_gateway_close(&s_->gateway);
        for (size_t i = 0; i < 3 && s_->gateway.config; ++i) {
            size_t work{};
            xlink_gateway_step(&s_->gateway, s_->slots.size(), &work);
            xlink_gateway_close(&s_->gateway);
        }
    }
    for (auto& a : s_->attached) {
        a.incoming->receive = nullptr;
        a.incoming->context = nullptr;
        a.outgoing->complete = nullptr;
        a.outgoing->context = nullptr;
    }
}
std::optional<uint64_t> GatewayRuntime::nextWake() const {
    std::optional<uint64_t> wake;
    for (auto& slot : s_->slots)
        if (slot.state) {
            auto due = std::min(slot.downstream_deadline_us, slot.result_deadline_us);
            if (!wake || due < *wake)
                wake = due;
        }
    return wake;
}
Json GatewayRuntime::associations() const {
    return Json(s_->history);
}
} // namespace studio
