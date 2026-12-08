#include "reliable_lane.hpp"
namespace studio {
ReliableLane::ReliableLane(const Deployment& d, const ReliableService& r, NodeIdentity local,
                           ITransportPort& port, TicketSource& tickets, Transactions& book,
                           xlink_messaging_identity_t& identity, BusinessHandler handler,
                           std::function<void(FrameHandoff)> handoff, StreamWorker* storage)
    : service_(r), revision_(d.revision), server_(local == NodeIdentity::from(r.target)),
      port_(port), tickets_(tickets), book_(book), handler_(std::move(handler)),
      handoff_(std::move(handoff)), ingress_(d.ingress(r.interface)), local_(local),
      request_size_(r.kind == "STREAM" ? r.max_block : d.schema(r.request_schema).size),
      response_size_(r.kind == "RPC" ? d.schema(r.response_schema).size : 0),
      pending_(server_ ? 0 : r.slots), history_(server_ ? r.slots : 0),
      requests_(r.slots, Bytes(request_size_)), responses_(history_.size(), Bytes(response_size_)),
      copied_(std::max(request_size_, response_size_) + 128), scratch_(copied_.size()),
      assembly_(copied_.size()) {
    if (r.kind == "STREAM") {
        if (!storage)
            throw std::logic_error("missing stream storage worker");
        stream_ = std::make_unique<StreamSlot>(d, r, server_, *storage, identity, send, this);
    }
    if (!stream_ && server_ && !handler_)
        throw std::invalid_argument("missing local service handler");
    results_.reserve(history_.size());
    active_.reserve(pending_.size());
    const auto& peer = server_ ? r.source : r.target;
    peer_ = {peer.generation, peer.node};
    binding_.context = this;
    binding_.incoming = server_;
    binding_.receive = server_ ? receive : nullptr;
    binding_.complete = server_ ? nullptr : complete;
    binding_.local_endpoint = server_ ? r.target.endpoint : r.source.endpoint;
    binding_.peer_endpoint = peer.endpoint;
    binding_.max_request = request_size_;
    binding_.max_response = response_size_;
    binding_.kind = r.kind == "RPC" ? XLINK_CANONICAL_REQUEST : XLINK_CANONICAL_EVENT;
    binding_.ack_stage = r.kind == "RPC"       ? 0
                         : r.ack == "received" ? XLINK_CANONICAL_RECEIVED
                                               : XLINK_CANONICAL_DELIVERED;
    binding_.traffic_class = 2;
    binding_.feedback_class = 1;
    for (size_t i = 0; i < pending_.size(); ++i) {
        pending_[i].bytes = requests_[i].data();
        pending_[i].capacity = request_size_;
    }
    for (size_t i = 0; i < history_.size(); ++i) {
        history_[i].request = requests_[i].data();
        history_[i].request_capacity = request_size_;
        history_[i].response = responses_[i].data();
        history_[i].response_capacity = response_size_;
    }
    config_ = {local.generation,
               &identity,
               &peer_,
               &binding_,
               pending_.data(),
               history_.data(),
               send,
               this,
               r.retry_us,
               r.retry_span_us,
               r.residence_us,
               r.hold_us,
               local.domain,
               local.node,
               1,
               1,
               uint8_t(pending_.size()),
               uint8_t(history_.size()),
               r.attempts};
    auto clock = [](void*) { return steady_us(); };
    uint8_t mode = r.mode == "fd" ? XLINK_TRANSPORT_SEGMENT_FD : XLINK_TRANSPORT_SEGMENT_CLASSIC;
    const uint16_t capacity = uint16_t(copied_.size());
    tx_lane_.can_id = server_ ? r.feedback_can : r.forward_can;
    tx_lane_.generation = r.mapping;
    tx_lane_.max_record = capacity;
    tx_lane_.max_lifetime_us = r.residence_us;
    tx_lane_.residence_us = r.residence_us;
    tx_lane_.period_us = r.period_us;
    tx_lane_.burst = 1;
    tx_lane_.mode = mode;
    tx_slot_.copy_data = copied_.data();
    tx_slot_.copy_capacity = capacity;
    tx_cfg_ = {&tx_lane_, &tx_slot_, 1, 1, frame_.data(), 64, clock, this, offer, this};
    output_ = {&tx_,
               scratch_.data(),
               clock,
               this,
               r.mapping,
               r.residence_us,
               capacity,
               0,
               XLINK_TRANSPORT_TRUSTED_LINK};
    rx_lane_ = {server_ ? r.forward_can : r.feedback_can,
                peer.node,
                1,
                capacity,
                mode,
                r.residence_us,
                r.silence_us,
                r.residence_us,
                uint32_t((999999ULL + r.period_us) / r.period_us),
                1,
                127};
    rx_slot_.data = assembly_.data();
    rx_slot_.capacity = capacity;
    input_ = {&rx_lane_, accept,    this,        clock,
              this,      r.mapping, r.interface, XLINK_TRANSPORT_TRUSTED_LINK};
    rx_cfg_ = {&rx_lane_, &rx_slot_, xlink_messaging_can_accept, &input_, r.interface, 1, 1};
    barrier_ = steady_us();
    ready_ = barrier_ + r.residence_us;
    checked(xlink_transport_tx_init(&tx_, &tx_cfg_), "initialize reliable CAN TX");
    checked(xlink_transport_rx_init(&rx_, &rx_cfg_), "initialize reliable CAN RX");
    if (!stream_) {
        runtime_.configure(local_, clock, this);
        checked(runtime_.openDelivery(delivery_, config_, service_.id, server_),
                "initialize SDK delivery runtime");
    }
}
ReliableLane::~ReliableLane() {
    if (bound_)
        xlink_transport_rx_close(&rx_, rx_lane_.can_id, service_.mapping);
    xlink_transport_rx_deinit(&rx_);
    if (stream_)
        stream_.reset();
    else if (runtime_.value.config)
        xlink_deinit(&runtime_.value);
    xlink_transport_tx_stop(&tx_, 0, service_.mapping);
    size_t done{};
    xlink_transport_tx_step(&tx_, 16, &done);
    xlink_transport_tx_deinit(&tx_);
}
void ReliableLane::submit(OperationId id, Bytes payload, MonoTime deadline, std::string key) {
    if (stream_ || server_ || retired_ || payload.size() != request_size_ || key.size() > 128)
        throw std::invalid_argument("service direction, generation, size or operation key invalid");
    TransactionSnapshot row;
    row.operation = id;
    row.service = service_.id;
    row.session = tickets_.generation;
    row.interface = ingress_.interface;
    row.source = service_.source;
    row.target = service_.target;
    row.operation_key = std::move(key);
    row.admitted = steady_us();
    row.deadline = deadline;
    row.request = std::move(payload);
    row.completion = service_.kind == "RPC" ? "response" : service_.ack;
    row.revision = revision_;
    row.link_generation = ingress_.link_generation;
    row.mapping_generation = service_.mapping;
    row.request_schema = service_.request_schema;
    if (service_.kind == "RPC")
        row.response_schema = service_.response_schema;
    row.attempts.reserve(service_.attempts);
    row.response.reserve(response_size_);
    xlink_delivery_token_t token{};
    auto& admitted = book_.rows.emplace(id, std::move(row)).first->second;
    auto send = service_.kind == "RPC" ? xlink_rpc_call : xlink_event_send;
    auto result = send(&runtime_.value, service_.id, admitted.request.data(),
                       uint16_t(admitted.request.size()), deadline, &token);
    if (result != XLINK_OK) {
        book_.rows.erase(id);
        checked(result, "admit transaction");
    }
    admitted.message = token.id;
    active_.emplace_back(token.id, id);
    book_.record(admitted);
}
void ReliableLane::cancel(const TransactionSnapshot& row) {
    checked(xlink_cancel(&runtime_.value, local_.node, {local_.generation, row.message}),
            "cancel local transaction");
}
xlink_status_t ReliableLane::send(void* ctx, const xlink_canonical_record_t* r,
                                  uint64_t deadline) noexcept try {
    auto& s = *static_cast<ReliableLane*>(ctx);
    if (!s.bound_)
        return XLINK_BUSY;
    auto rc = xlink_messaging_can_send(&s.output_, r, deadline);
    if (rc == XLINK_OK) {
        s.tx_deadline_ = deadline;
        if (!s.stream_ && !s.server_) {
            bool rpc = r->kind == XLINK_CANONICAL_REQUEST;
            auto entry = s.active(rpc ? r->identity.rpc.message_id : r->identity.event.message_id);
            if (entry == s.active_.end())
                return XLINK_INVALID;
            auto& row = s.book_.rows.at(entry->second);
            if (rpc)
                row.transaction = r->identity.rpc.transaction_id;
            row.attempts.push_back(steady_us());
            row.state = TransactionState::WaitingFeedback;
            s.book_.record(row);
        }
    }
    return rc;
} catch (...) {
    return XLINK_IO;
}
xlink_status_t ReliableLane::accept(void* ctx, const xlink_canonical_record_t* r,
                                    uint64_t now) noexcept {
    auto& s = *static_cast<ReliableLane*>(ctx);
    if (s.stream_)
        return s.stream_->accept(r, now, {s.feedback_frame_.id, s.ingress_});
    if (s.server_ && r->payload_size != s.request_size_)
        return XLINK_DENIED;
    if (!s.server_ && r->kind == XLINK_CANONICAL_RESPONSE && !r->code &&
        r->payload_size != s.response_size_)
        return XLINK_DENIED;
    auto rc = xlink_ingress(&s.runtime_.value, r, now, nullptr);
    if (s.server_ && rc == XLINK_BUSY)
        ++s.history_busy_;
    if (s.server_ && rc == XLINK_DENIED)
        ++s.denied_;
    return rc;
}
xlink_transport_offer_t ReliableLane::offer(void* ctx, const xlink_transport_frame_t* f,
                                            xlink_transport_ticket_t) noexcept try {
    auto& s = *static_cast<ReliableLane*>(ctx);
    if (s.tickets_.serial == UINT64_MAX)
        return XLINK_TRANSPORT_FAILED;
    Frame frame;
    frame.ingress = s.ingress_;
    frame.can = f->can_id;
    frame.size = f->size;
    frame.dlc = dlc_for_size(f->size);
    if (f->flags & XLINK_TRANSPORT_FD)
        frame.flags |= FD;
    std::copy_n(f->data, f->size, frame.data.begin());
    auto now = steady_us();
    TxTicket ticket{s.tickets_.generation, ++s.tickets_.serial};
    auto result = s.port_.submit(frame, ticket, now, s.tx_deadline_);
    if (result.ticket != ticket)
        return XLINK_TRANSPORT_FAILED;
    s.handoff_({ticket, s.ingress_.interface, s.service_.id, now, result.status, true});
    if (result.status == SubmitStatus::Busy) {
        s.blocked_ = true;
        s.retry_write_ = now + 1000;
        return XLINK_TRANSPORT_BUSY;
    }
    return result.status == SubmitStatus::DriverAccepted ? XLINK_TRANSPORT_COPIED
                                                         : XLINK_TRANSPORT_FAILED;
} catch (...) {
    return XLINK_TRANSPORT_FAILED;
}
xlink_status_t ReliableLane::receive(void* ctx, xlink_delivery_token_t token, const uint8_t* data,
                                     uint16_t size) noexcept try {
    auto& s = *static_cast<ReliableLane*>(ctx);
    auto answer = s.handler_({data, size});
    if (!answer)
        return XLINK_BUSY;
    if (s.service_.kind == "RPC") {
        if (answer->payload.size() > s.response_size_ ||
            (!answer->code && answer->payload.size() != s.response_size_))
            return XLINK_INVALID;
        s.results_.emplace_back(token, std::move(*answer));
    } else if (answer->code)
        return XLINK_DENIED;
    ++s.adoptions_;
    return XLINK_OK;
} catch (...) {
    return XLINK_IO;
}
void ReliableLane::complete(void* ctx, xlink_delivery_token_t token, xlink_status_t rc,
                            uint8_t code, const uint8_t* bytes, uint16_t size) {
    auto& s = *static_cast<ReliableLane*>(ctx);
    auto it = s.active(token.id);
    if (it == s.active_.end())
        return;
    auto& row = s.book_.rows.at(it->second);
    s.active_.erase(it);
    row.finished = steady_us();
    row.status = status_name(rc);
    if (rc == XLINK_OK) {
        row.state = TransactionState::Settled;
        row.code = code;
        row.feedback_frame = s.feedback_frame_;
        if (s.feedback_frame_.id)
            row.feedback_record = s.feedback_frame_.id;
        if (s.service_.kind == "RPC") {
            row.remote = code ? RemoteOutcome::ReportedFailure : RemoteOutcome::ReportedSuccess;
            if (size)
                row.response.assign(bytes, bytes + size);
        } else
            row.completion = code == XLINK_CANONICAL_RECEIVED ? "peer_received" : "peer_delivered";
    } else
        row.state = rc == XLINK_TIMEOUT     ? TransactionState::Timeout
                    : rc == XLINK_CANCELLED ? TransactionState::Cancelled
                                            : TransactionState::Failed;
    if (s.retired_ && rc == XLINK_CANCELLED)
        row.status = s.retirement_reason_;
    s.book_.record(row);
}
void ReliableLane::bindWhenReady(MonoTime now) {
    if (!bound_ && now >= ready_) {
        xlink_transport_barrier_t proof{barrier_, true, true, true};
        checked(xlink_transport_rx_bind(&rx_, rx_lane_.can_id, service_.mapping, &proof, now),
                "bind reliable RX");
        bound_ = true;
    }
}
void ReliableLane::feed(const Frame& f) {
    // SocketCAN marks frames from other local sockets with MSG_DONTROUTE.
    // A peer can be on this host. The deployed inbound CAN ID is exclusive
    // and different from our TX ID; Delivery also checks the full peer identity.
    if (retired_ || f.ingress != ingress_ || f.can != rx_lane_.can_id || f.media.index() ||
        !(f.flags & Extended) || (f.flags & (Error | RTR | Gap | Tick | LocalTx)))
        return;
    xlink_transport_frame_t native{
        f.can, f.data.data(), f.size,
        uint8_t(XLINK_TRANSPORT_EXTENDED | ((f.flags & FD) ? XLINK_TRANSPORT_FD : 0))};
    if (!xlink_transport_frame_valid(&native, xlink_transport_mtu(rx_lane_.mode)))
        return;
    auto now = steady_us();
    bindWhenReady(now);
    bool consumed{};
    feedback_frame_ = f;
    auto status = xlink_transport_rx_feed(&rx_, &native, now, &consumed);
    if (status == XLINK_EXHAUSTED) {
        retired_ = true;
        retirement_reason_ = "mapping_exhausted";
        if (stream_)
            stream_->cancel();
        else
            checked(xlink_deinit(&runtime_.value), "close exhausted reliable mapping");
        xlink_transport_tx_stop(&tx_, 0, service_.mapping);
    }
    if (status != XLINK_OK && status != XLINK_BUSY)
        ++rejected_;
}
void ReliableLane::step() {
    if (retired_) {
        if (stream_)
            stream_->step(false);
        return;
    }
    if (stream_)
        stream_->collect();
    auto now = steady_us();
    bindWhenReady(now);
    if (bound_)
        xlink_transport_rx_service(&rx_, rx_lane_.can_id, now);
    size_t done{};
    if (stream_)
        stream_->step(bound_);
    else
        checked(xlink_step(&runtime_.value, 16, &done), "advance reliable delivery");
    for (auto& [token, reply] : results_)
        checked(xlink_rpc_reply(&runtime_.value, local_.node, token, reply.code,
                                reply.payload.data(), uint16_t(reply.payload.size())),
                "cache RPC result");
    results_.clear();
    if (blocked_ && waitingWritable() && port_.writable()) {
        checked(xlink_transport_tx_writable(&tx_, 0, service_.mapping), "wake reliable TX");
        blocked_ = false;
    }
    checked(xlink_transport_tx_step(&tx_, 16, &done), "advance reliable TX");
    uint64_t wake{};
    if (!xlink_transport_tx_next(&tx_, steady_us(), &wake))
        blocked_ = false;
}
bool ReliableLane::waitingWritable() const {
    return !retired_ && blocked_ && steady_us() >= retry_write_;
}
std::optional<MonoTime> ReliableLane::nextWake() const {
    if (retired_)
        return stream_ ? stream_->nextWake() : std::nullopt;

    auto now = steady_us();
    std::optional<MonoTime> wake;
    uint64_t at{};
    uint32_t can{};
    auto add = [&](MonoTime t) {
        if (!wake || t < *wake)
            wake = t;
    };
    if (!bound_)
        add(ready_);
    if (stream_) {
        if (auto time = stream_->nextWake())
            add(*time);
    } else if (xlink_next_deadline(&runtime_.value, &at) == XLINK_OK)
        add(at);
    if (xlink_transport_tx_next(&tx_, now, &at))
        add(at);
    if (xlink_transport_rx_next(&rx_, now, &can, &at))
        add(at);
    if (blocked_ && (now < retry_write_ || port_.writable()))
        add(retry_write_);
    return wake;
}
void ReliableLane::retire(uint64_t generation) {
    if (generation <= peer_.generation)
        throw std::invalid_argument("peer generation must increase");
    retired_ = true;
    if (stream_) {
        stream_->cancel();
        peer_.generation = generation;
    } else
        checked(xlink_delivery_rebind_peer(&delivery_, 0, generation, steady_us()),
                "retire peer generation");
    xlink_transport_tx_stop(&tx_, 0, service_.mapping);
    size_t work{};
    xlink_transport_tx_step(&tx_, 16, &work);
    if (bound_) {
        xlink_transport_rx_close(&rx_, rx_lane_.can_id, service_.mapping);
        bound_ = false;
    }
}
Json ReliableLane::stats() const {
    return {{"service", service_.id},
            {"incoming", server_},
            {"adoptions", adoptions_},
            {"rejected", rejected_},
            {"ingress_busy", history_busy_},
            {"delivery_denied", denied_},
            {"active", bound_ && !retired_},
            {"peer_generation", peer_.generation},
            {"retired", retired_}};
}
} // namespace studio
