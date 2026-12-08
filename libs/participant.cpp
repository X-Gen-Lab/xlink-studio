#include "sample_lane.hpp"
#include <atomic>
#include <chrono>
#include <thread>
#include <utility>

namespace studio {
namespace {
const ChannelBinding& binding(const Deployment& d, IngressIdentity in, uint32_t id) {
    d.resolve(in);
    const ChannelBinding* found{};
    for (auto& b : d.bindings) {
        if (b.flow != id || b.interface != in.interface)
            continue;
        if (found)
            throw std::invalid_argument("ambiguous sample channel");
        found = &b;
    }
    if (!found)
        throw std::invalid_argument("sample channel not deployed");
    return *found;
}
const Schema& schema(const Deployment& d, const Flow& flow) {
    auto* result = d.schema(flow);
    if (!result || flow.kind != "SAMPLE")
        throw std::invalid_argument("expected SAMPLE schema");
    return *result;
}
} // namespace
MonoTime steady_us() {
    static const auto epoch = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                 epoch)
        .count();
}
uint64_t new_session_id() {
    static std::atomic_uint64_t next{1};
    auto id = next.load();
    while (id && !next.compare_exchange_weak(id, id + 1)) {
    }
    if (!id)
        throw std::overflow_error("session generation exhausted");
    return id;
}
SampleLane::SampleLane(const Deployment& d, IngressIdentity in, ITransportPort& port,
                       const SamplePublication& cfg, Now now, TicketSource& tickets,
                       std::function<void(FrameHandoff)> evidence)
    : peer_(d.flow(cfg.flow), schema(d, d.flow(cfg.flow)), binding(d, in, cfg.flow), true, nullptr,
            this, send),
      port_(port), ingress_(in), now_(std::move(now)), tickets_(tickets),
      evidence_(std::move(evidence)), copied_(peer_.lane.max_record),
      encoded_(peer_.lane.max_record) {
    lane_.can_id = peer_.binding.can;
    lane_.generation = peer_.binding.generation;
    lane_.max_record = peer_.lane.max_record;
    lane_.max_lifetime_us = cfg.lifetime_us;
    lane_.residence_us = cfg.residence_us;
    lane_.period_us = cfg.period_us;
    lane_.burst = 1;
    lane_.mode = peer_.lane.mode;
    slot_.copy_data = copied_.data();
    slot_.copy_capacity = uint16_t(copied_.size());
    config_ = {&lane_,
               &slot_,
               1,
               1,
               frame_.data(),
               uint8_t(frame_.size()),
               [](void* ctx) { return static_cast<SampleLane*>(ctx)->now_(); },
               this,
               offer,
               this};
    checked(xlink_transport_tx_init(&tx_, &config_), "initialize transmit lane");
}
SampleLane::~SampleLane() {
    xlink_transport_tx_stop(&tx_, 0, lane_.generation);
    size_t done{};
    // Every installed provider synchronously relinquishes caller storage.
    xlink_transport_tx_step(&tx_, 16, &done);
    xlink_transport_tx_deinit(&tx_);
}
void SampleLane::begin(SamplePublication cfg) {
    if (request_)
        throw std::runtime_error("sample lane busy");
    if (cfg.payload.size() != peer_.schema.size || !cfg.count || !cfg.residence_us ||
        cfg.period_us != lane_.period_us || cfg.residence_us != lane_.residence_us ||
        cfg.lifetime_us != lane_.max_lifetime_us)
        throw std::invalid_argument("sample payload or lane timing contract mismatch");
    peer_.sequence = cfg.sequence;
    request_ = std::move(cfg);
    result_ = {};
    released_.reset();
    admitted_ = blocked_ = false;
    retry_ = now_();
    deadline_ = retry_ + lane_.max_lifetime_us;
}
xlink_transport_offer_t SampleLane::offer(void* ctx, const xlink_transport_frame_t* in,
                                          xlink_transport_ticket_t) noexcept try {
    auto& self = *static_cast<SampleLane*>(ctx);
    if (self.tickets_.serial == UINT64_MAX)
        return XLINK_TRANSPORT_FAILED;
    TxTicket ticket{self.tickets_.generation, ++self.tickets_.serial};
    Frame frame;
    frame.can = in->can_id;
    frame.ingress = self.ingress_;
    frame.size = in->size;
    frame.dlc = dlc_for_size(in->size);
    if (in->flags & XLINK_TRANSPORT_FD)
        frame.flags |= FD;
    std::copy_n(in->data, in->size, frame.data.begin());
    auto now = self.now_();
    auto result = self.port_.submit(frame, ticket, now, self.deadline_);
    if (result.ticket != ticket)
        return XLINK_TRANSPORT_FAILED;
    if (result.status == SubmitStatus::DriverAccepted) {
        ++self.result_.driver_accepted;
        self.last_access_ = self.now_();
    }
    if (self.evidence_)
        self.evidence_({ticket, self.ingress_.interface, self.peer_.flow.id, now, result.status});
    if (result.status == SubmitStatus::DriverAccepted)
        return XLINK_TRANSPORT_COPIED;
    if (result.status == SubmitStatus::Busy) {
        self.blocked_ = true;
        self.retry_ = now + 1000; // Kernel queue pressure can coexist with a writable fd.
        return XLINK_TRANSPORT_BUSY;
    }
    return XLINK_TRANSPORT_FAILED;
} catch (...) {
    return XLINK_TRANSPORT_FAILED;
}
void SampleLane::release(void* ctx, xlink_status_t status) {
    static_cast<SampleLane*>(ctx)->released_ = status;
}
xlink_status_t SampleLane::send(void* context, const xlink_canonical_record_t* record,
                                uint64_t expires) noexcept {
    auto& lane = *static_cast<SampleLane*>(context);
    size_t length = XLINK_COMPACT_RECORD_SIZE;
    auto status =
        lane.lane_.mode == XLINK_TRANSPORT_COMPACT
            ? xlink_compact_encode(record->identity.sequence, record->payload, record->payload_size,
                                   lane.encoded_.data(), lane.encoded_.size())
            : xlink_canonical_encode(record, lane.encoded_.data(), lane.encoded_.size(), &length);
    if (status != XLINK_OK)
        return status;
    xlink_transport_tx_record_t tx{lane.encoded_.data(), uint16_t(length), expires,
                                   XLINK_TRANSPORT_COPY, release,          &lane};
    return xlink_transport_tx_submit(&lane.tx_, 0, lane.lane_.generation, &tx);
}
xlink_status_t SampleLane::submit(MonoTime now) {
    const auto& cfg = *request_;
    peer_.now = now;
    return xlink_publish_until(&peer_.runtime, cfg.flow, cfg.payload.data(),
                               uint16_t(cfg.payload.size()), deadline_);
}
bool SampleLane::step(MonoTime now, size_t work_budget) {
    if (!request_ || !work_budget)
        return false;
    if (!admitted_) {
        if (now >= deadline_)
            return cancel("timeout");
        if (now < retry_)
            return false;
        auto status = submit(now);
        if (status == XLINK_BUSY) {
            // With one outstanding COPY the only other admission gates are the
            // token bucket and transfer-ID wrap residence.
            auto token = last_admit_ + lane_.period_us;
            auto residence = last_access_ + lane_.residence_us;
            retry_ = std::min(deadline_, token > now ? token : std::max(now + 1, residence));
            return false;
        }
        if (status != XLINK_OK)
            return cancel(status_name(status));
        admitted_ = true;
        last_admit_ = now_();
    }
    if (blocked_ && now >= retry_ && port_.writable()) {
        checked(xlink_transport_tx_writable(&tx_, 0, lane_.generation), "writable");
        blocked_ = false;
    }
    size_t work{};
    checked(xlink_transport_tx_step(&tx_, work_budget, &work), "advance transmit lane");
    if (!released_)
        return false;
    auto status = *released_;
    released_.reset();
    admitted_ = blocked_ = false;
    if (status != XLINK_OK)
        return cancel(status_name(status));
    ++result_.locally_released;
    if (result_.locally_released == request_->count) {
        request_.reset();
        return true;
    }
    retry_ = last_admit_ + lane_.period_us;
    deadline_ = retry_ + lane_.max_lifetime_us;
    return false;
}
bool SampleLane::waitingWritable() const {
    return blocked_ && now_() >= retry_;
}
std::optional<MonoTime> SampleLane::nextWake() const {
    if (!request_)
        return {};
    if (!admitted_)
        return std::min(deadline_, retry_);
    auto now = now_();
    MonoTime wake = deadline_;
    xlink_transport_tx_next(&tx_, now, &wake);
    if (blocked_ && (now < retry_ || port_.writable()))
        wake = std::min(wake, retry_);
    return wake;
}
void SampleLane::quiesce() {
    if (request_)
        cancel("session_stopped");
}
bool SampleLane::cancel(std::string reason) {
    if (admitted_) {
        xlink_transport_tx_cancel(&tx_, 0, lane_.generation);
        size_t done{};
        xlink_transport_tx_step(&tx_, 16, &done);
    }
    request_.reset();
    admitted_ = blocked_ = false;
    result_.error = std::move(reason);
    return true;
}
PublicationSummary publish_sample(const Deployment& d, IngressIdentity ingress,
                                  ITransportPort& port, const SamplePublication& cfg,
                                  const EmitFrame& emit, IRuntimeClock* clock) {
    auto now = [clock] { return clock ? clock->now() : steady_us(); };
    auto wait = [&](MonoTime wake) {
        if (clock)
            clock->wait_until(wake);
        else if (auto current = now(); current < wake)
            std::this_thread::sleep_for(std::chrono::microseconds(wake - current));
    };
    TicketSource tickets{new_session_id()};
    SampleLane lane(d, ingress, port, cfg, now, tickets, {});
    lane.begin(cfg);
    while (!lane.step(now(), 16)) {
        port.poll(emit, now(), 32);
        wait(std::min(*lane.nextWake(), now() + 1000));
    }
    port.poll(emit, now(), 32);
    auto result = lane.result();
    port.stopIngress();
    auto deadline = now() + cfg.lifetime_us;
    auto drain = port.drain();
    while (drain == DrainStatus::Pending && now() < deadline) {
        wait(std::min(now() + 1000, deadline));
        drain = port.drain();
    }
    try {
        if (drain == DrainStatus::Drained)
            port.close();
        else
            throw std::runtime_error("driver_drain_unconfirmed");
    } catch (const std::exception& e) {
        if (!result.error)
            result.error = e.what();
    }
    return result;
}
} // namespace studio
