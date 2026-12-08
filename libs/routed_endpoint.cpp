#include "routed_endpoint.hpp"
#include "peer.hpp"
namespace studio {
RoutedEndpoint::RoutedEndpoint(const NetworkRpc& r, bool incoming, uint32_t residence,
                               xlink_messaging_identity_t& identity, Send send_fn,
                               BusinessHandler handler, uint32_t delay)
    : rpc(r), server(incoming), own(incoming ? r.target : r.source),
      remote(incoming ? r.source : r.target), send_(std::move(send_fn)),
      handler_(std::move(handler)), delay_(delay), sent_(r.request_size), request_(r.request_size),
      result_(r.response_size) {
    peer_ = {remote.generation, remote.node};
    pending_.bytes = sent_.data();
    pending_.capacity = sent_.size();
    history_.request = request_.data();
    history_.request_capacity = request_.size();
    history_.response = result_.data();
    history_.response_capacity = result_.size();
    binding.context = this;
    binding.local_endpoint = own.endpoint;
    binding.peer_endpoint = remote.endpoint;
    binding.max_request = r.request_size;
    binding.max_response = r.response_size;
    binding.kind = XLINK_CANONICAL_REQUEST;
    binding.traffic_class = binding.feedback_class = 2;
    binding.incoming = server;
    if (server)
        binding.receive = receive;
    else
        binding.complete = complete;
    config_ = {own.generation,
               &identity,
               &peer_,
               &binding,
               server ? nullptr : &pending_,
               server ? &history_ : nullptr,
               send,
               this,
               std::max(1u, r.deadline_us / 4),
               r.deadline_us,
               residence,
               std::max(r.deadline_us, residence),
               own.domain,
               own.node,
               1,
               1,
               uint8_t(!server),
               uint8_t(server),
               4};
}
void RoutedEndpoint::start(uint64_t now) {
    now_ = now;
    runtime_.configure(
        NodeIdentity::from(own), [](void* p) { return static_cast<RoutedEndpoint*>(p)->now_; },
        this);
    checked(runtime_.openDelivery(sdk, config_, rpc.id, server), "assemble routed runtime");
}
RoutedEndpoint::~RoutedEndpoint() {
    if (runtime_.value.config)
        xlink_deinit(&runtime_.value);
}
void RoutedEndpoint::stop(uint64_t now) {
    now_ = now;
    if (work_) {
        checked(xlink_rpc_reply(&runtime_.value, own.node, *work_, reply_.code,
                                reply_.payload.data(), reply_.payload.size()),
                "settle adopted handler on close");
        work_.reset();
    }
    if (runtime_.value.config)
        checked(xlink_deinit(&runtime_.value), "close routed delivery");
}
xlink_status_t RoutedEndpoint::send(void* ctx, const xlink_canonical_record_t* r,
                                    uint64_t deadline) noexcept try {
    return static_cast<RoutedEndpoint*>(ctx)->send_(*r, deadline);
} catch (...) {
    return XLINK_IO;
}
xlink_status_t RoutedEndpoint::ingress(const xlink_canonical_record_t& r, uint64_t now) {
    if (server ? r.kind != XLINK_CANONICAL_REQUEST || r.payload_size != rpc.request_size
               : r.kind != XLINK_CANONICAL_RESPONSE ||
                     (!r.code && r.payload_size != rpc.response_size))
        return XLINK_DENIED;
    now_ = now;
    return xlink_ingress(&runtime_.value, &r, now, nullptr);
}
xlink_status_t RoutedEndpoint::receive(void* ctx, xlink_delivery_token_t token, const uint8_t* data,
                                       uint16_t size) noexcept try {
    auto& l = *static_cast<RoutedEndpoint*>(ctx);
    if (!l.handler_ || size != l.rpc.request_size)
        return XLINK_DENIED;
    if (l.work_)
        return XLINK_BUSY;
    auto reply = l.handler_({data, size});
    if (!reply)
        return XLINK_BUSY;
    if (reply->payload.size() > l.rpc.response_size ||
        (!reply->code && reply->payload.size() != l.rpc.response_size) || reply->code >= 0xf0) {
        reply = BusinessReply{uint8_t(XLINK_INVALID), {}};
    }
    l.reply_ = std::move(*reply);
    l.work_ = token;
    l.ready_ = l.now_ + l.delay_;
    ++l.executions;
    return XLINK_OK;
} catch (...) {
    return XLINK_IO;
}
void RoutedEndpoint::complete(void* ctx, xlink_delivery_token_t, xlink_status_t status,
                              uint8_t code, const uint8_t* data, uint16_t n) noexcept {
    auto& l = *static_cast<RoutedEndpoint*>(ctx);
    l.status = status;
    l.code = code;
    ++l.completions;
    if (n)
        try {
            l.response.assign(data, data + n);
        } catch (...) {
            l.status = XLINK_IO;
        }
}
xlink_delivery_token_t RoutedEndpoint::submit(const Bytes& data, uint64_t deadline, uint64_t now) {
    if (server || data.size() != rpc.request_size || deadline <= now ||
        deadline - now > rpc.deadline_us)
        throw std::invalid_argument("invalid routed request size, direction or deadline");
    now_ = now;
    xlink_delivery_token_t t{};
    checked(xlink_rpc_call(&runtime_.value, rpc.id, data.data(), data.size(), deadline, &t),
            "submit routed RPC");
    operation_ = t;
    status = XLINK_BUSY;
    code = 0;
    response.clear();
    return t;
}
void RoutedEndpoint::step(uint64_t now) {
    now_ = now;
    size_t done{};
    checked(xlink_step(&runtime_.value, 8, &done), "advance routed delivery");
    if (work_ && now >= ready_) {
        checked(xlink_rpc_reply(&runtime_.value, own.node, *work_, reply_.code,
                                reply_.payload.data(), reply_.payload.size()),
                "resolve routed service");
        work_.reset();
    }
}
std::optional<uint64_t> RoutedEndpoint::next(uint64_t now) const {
    std::optional<uint64_t> wake;
    uint64_t t{};
    now_ = now;
    if (xlink_next_deadline(&runtime_.value, &t) == XLINK_OK)
        wake = t;
    if (work_ && (!wake || ready_ < *wake))
        wake = ready_;
    return wake;
}
Json RoutedEndpoint::snapshot() const {
    return {{"service", rpc.id},
            {"domain", own.domain},
            {"local_node", own.node},
            {"incoming", server},
            {"executions", executions},
            {"completions", completions},
            {"message", operation_ ? Json(operation_->id) : Json(nullptr)},
            {"local_status", status_name(status)},
            {"response_code", status == XLINK_OK ? Json(code) : Json(nullptr)},
            {"response_hex", hex(response.data(), response.size())},
            {"remote_outcome", status != XLINK_OK             ? "unknown"
                               : code >= 0xf0 && code <= 0xf5 ? "proxy_error"
                               : code                         ? "reported_failure"
                                                              : "reported_success"}};
}
} // namespace studio
