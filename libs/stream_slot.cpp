#include "stream_slot.hpp"
namespace studio {
StreamWorker::StreamWorker(std::function<void()> notify)
    : notify_(std::move(notify)), thread_([this] {
          for (;;) {
              std::packaged_task<void()> job;
              {
                  std::unique_lock lock(mutex_);
                  wake_.wait(lock, [&] { return closing_ || !jobs_.empty(); });
                  if (jobs_.empty())
                      return;
                  job = std::move(jobs_.front());
                  jobs_.pop_front();
              }
              job();
              notify_();
          }
      }) {}
StreamWorker::~StreamWorker() {
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
    }
    wake_.notify_all();
    thread_.join();
}
StreamSlot::StreamSlot(const Deployment& d, const ReliableService& s, bool receiver,
                       StreamWorker& w, xlink_messaging_identity_t& identity,
                       xlink_messaging_send_fn send, void* ctx)
    : service_(s), worker_(w), identity_(identity), send_(send), context_(ctx), receiver_(receiver),
      deployment_(content_digest(d.document)), buffer_(s.max_block) {}
void StreamSlot::start(uint64_t session, uint64_t transfer, TransferRequest req,
                       const Json& checkpoint, bool automatic_credit) {
    if (busy())
        throw std::runtime_error("previous stream or its history is active");
    if (receiver_ != req.incoming_stream.has_value() || receiver_ != req.source_file.empty() ||
        req.manifest.empty() || req.authorization_reference.empty() ||
        req.authorization_reference.size() > 256)
        throw std::invalid_argument("stream role, file binding or authorization invalid");
    ObjectDescriptor::parse(req.object.json());
    uint64_t id;
    if (receiver_) {
        id = *req.incoming_stream;
        if (last_incoming_ && id <= *last_incoming_)
            throw std::invalid_argument("incoming stream ID reused or stale");
    } else {
        checked(xlink_messaging_claim(&identity_, &id, nullptr), "allocate stream ID");
        if (!checkpoint.is_null() && id == checkpoint.at("protocol_stream_id"))
            checked(xlink_messaging_claim(&identity_, &id, nullptr),
                    "allocate fresh recovery stream ID");
    }
    auto address = [](Address a) {
        return Json::array({a.domain, a.node, a.endpoint, a.generation});
    };
    Json meta = {{"format", 1},
                 {"transfer_id", transfer},
                 {"session", session},
                 {"protocol_stream_id", id},
                 {"service", service_.id},
                 {"source", address(service_.source)},
                 {"target", address(service_.target)},
                 {"object", req.object.json()},
                 {"authorization_reference", req.authorization_reference},
                 {"deployment_digest", deployment_},
                 {"role", receiver_ ? "receiver" : "sender"}};
    auto store = std::make_shared<StreamStore>();
    auto object_size = req.object.size;
    bool paused = req.start_paused;
    job_ = worker_.post([store, req = std::move(req), meta = std::move(meta)]() mutable {
        return Result{store->prepare(req, std::move(meta)), {}};
    });
    job_kind_ = Prepare;
    store_ = std::move(store);
    read_buffer_.clear();
    row_ = {};
    row_.session = session;
    row_.transfer = transfer;
    row_.stream = id;
    row_.service = service_.id;
    row_.total = object_size;
    row_.started_us = steady_us();
    row_.max_block = service_.max_block;
    row_.incoming = receiver_;
    row_.paused = paused;
    row_.state = "preparing";
    if (receiver_)
        last_incoming_ = id;
    auto_credit_ = automatic_credit;
    cancelled_ = terminal_ = journaled_ = storage_failed_ = false;
}
void StreamSlot::collect() {
    if (!job_.valid() || job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    auto kind = std::exchange(job_kind_, None);
    try {
        auto result = job_.get();
        switch (kind) {
        case Prepare: {
            auto peer = [](Address a) {
                return xlink_stream_peer_t{a.generation, a.node, a.endpoint};
            };
            auto a = peer(service_.source), b = peer(service_.target);
            config_ = {&identity_,
                       send_,
                       context_,
                       receiver_ ? &sink_ : nullptr,
                       this,
                       buffer_.data(),
                       receiver_ ? b : a,
                       receiver_ ? a : b,
                       row_.stream,
                       row_.total,
                       result.offset,
                       service_.window,
                       service_.initial_credit,
                       service_.retry_us,
                       service_.idle_us,
                       service_.residence_us,
                       service_.hold_us,
                       service_.max_block,
                       service_.source.domain,
                       3,
                       service_.attempts};
            const auto& local = config_.local;
            runtime_.configure(
                {config_.domain, local.node, local.generation}, [](void*) { return steady_us(); },
                nullptr);
            checked(runtime_.openStream(stream_, config_, service_.id),
                    "assemble SDK Stream runtime");
            initialized_ = true;
            row_.state = "armed";
            row_.resume_offset = result.offset;
            if (receiver_)
                row_.durable = result.offset;
            else {
                row_.source_read = row_.locally_queued = result.offset;
                if (result.offset)
                    row_.durable = result.offset;
            }
            break;
        }
        case Read:
            row_.source_read =
                std::max(row_.source_read, result.offset + uint32_t(result.data.size()));
            read_buffer_ = std::move(result.data);
            break;
        case Append:
            row_.durable = result.offset;
            break;
        case Verify:
            row_.verified = true;
            break;
        case Journal:
            journaled_ = true;
            break;
        default:
            break;
        }
    } catch (const std::exception& e) {
        storage_failed_ = true;
        cancelled_ = true;
        row_.error = e.what();
        if (!initialized_) {
            terminal_ = true;
            row_.state = "failed";
        }
    }
}
xlink_status_t StreamSlot::write(void* ctx, uint32_t offset, const uint8_t* data,
                                 uint16_t size) noexcept try {
    auto& s = *static_cast<StreamSlot*>(ctx);
    if (s.storage_failed_)
        return XLINK_IO;
    if (s.job_.valid())
        return XLINK_BUSY;
    s.job_ = s.worker_.post([store = s.store_, offset, b = Bytes(data, data + size)] {
        store->append(offset, b);
        return Result{offset + uint32_t(b.size()), {}};
    });
    s.job_kind_ = Append;
    return XLINK_OK;
} catch (...) {
    return XLINK_IO;
}
xlink_status_t StreamSlot::finish(void* ctx, uint32_t total) noexcept try {
    auto& s = *static_cast<StreamSlot*>(ctx);
    if (s.storage_failed_)
        return XLINK_IO;
    if (s.row_.verified)
        return XLINK_OK;
    if (!s.job_.valid() && s.row_.durable == total) {
        s.job_ = s.worker_.post([store = s.store_] {
            store->verify();
            return Result{};
        });
        s.job_kind_ = Verify;
    }
    return XLINK_BUSY;
} catch (...) {
    return XLINK_IO;
}
void StreamSlot::advance(const xlink_stream_progress_t& p) {
    if (cancelled_) {
        if (p.phase != XLINK_STREAM_STOPPED && p.phase != XLINK_STREAM_FINISHED)
            xlink_runtime_stream_cancel(&runtime_.value, service_.id);
        return;
    }
    if (!receiver_ && p.phase == XLINK_STREAM_IDLE) {
        if (row_.paused)
            return;
        checked(xlink_runtime_stream_open(&runtime_.value, service_.id), "open stream");
        return;
    }
    if (p.phase != XLINK_STREAM_ACTIVE)
        return;
    if (receiver_) {
        uint32_t ceiling = p.next + std::min(service_.window, row_.total - p.next);
        if (auto_credit_ && !row_.paused && ceiling > p.limit)
            xlink_runtime_stream_grant(&runtime_.value, service_.id, ceiling);
        return;
    }
    if (row_.paused || job_.valid() || p.next != row_.locally_queued)
        return;
    if (p.next == row_.total) {
        xlink_runtime_stream_finish(&runtime_.value, service_.id);
        return;
    }
    if (read_buffer_.empty()) {
        auto count = uint16_t(std::min<uint32_t>(service_.max_block, row_.total - p.next));
        job_ = worker_.post([store = store_, offset = p.next, count] {
            return Result{offset, store->read(offset, count)};
        });
        job_kind_ = Read;
        return;
    }
    uint32_t bytes = read_buffer_.size();
    if (p.limit > p.next)
        bytes = std::min(bytes, p.limit - p.next);
    auto rc = xlink_runtime_stream_write(&runtime_.value, service_.id, read_buffer_.data(),
                                         uint16_t(bytes));
    if (rc == XLINK_OK) {
        row_.locally_queued = p.next + bytes;
        read_buffer_.clear();
    }
}
void StreamSlot::update(const xlink_stream_progress_t& p, MonoTime now) {
    auto previous = receiver_ ? row_.accepted : row_.peer_confirmed.value_or(row_.resume_offset);
    row_.credit = p.limit;
    if (receiver_)
        row_.accepted = p.next;
    else if (p.phase != XLINK_STREAM_IDLE && p.phase != XLINK_STREAM_OPENING &&
             (p.phase != XLINK_STREAM_STOPPED || row_.peer_confirmed))
        row_.peer_confirmed = p.next;
    auto prefix = receiver_ ? row_.accepted : row_.peer_confirmed.value_or(row_.resume_offset);
    if (prefix > previous && prefix > row_.resume_offset)
        row_.progress_us = now;
    static constexpr const char* names[] = {"armed",     "opening",  "active",
                                            "finishing", "finished", "stopped"};
    row_.state = names[p.phase];
    if (p.phase != XLINK_STREAM_FINISHED && p.phase != XLINK_STREAM_STOPPED)
        return;
    if (!terminal_) {
        terminal_ = true;
        terminal_at_ = now;
    }
    row_.fin_ack = !receiver_ && p.phase == XLINK_STREAM_FINISHED;
    if (storage_failed_)
        row_.state = "failed";
    if (p.phase == XLINK_STREAM_STOPPED && row_.error.empty())
        row_.error = status_name(p.outcome);
    if (!job_.valid() && !journaled_ && !storage_failed_) {
        job_ = worker_.post([store = store_, prefix = row_.peer_confirmed, state = row_.state] {
            store->progress(prefix, state);
            return Result{};
        });
        job_kind_ = Journal;
    }
    // A pending append may still advance the durable prefix after cancellation.
    // Publish the terminal journal before making the slot available for reuse.
    if ((journaled_ || storage_failed_) && !job_.valid() && now > terminal_at_ + service_.hold_us) {
        checked(xlink_deinit(&runtime_.value), "retire SDK Stream runtime");
        initialized_ = false;
    }
}
void StreamSlot::step(bool bound) {
    collect();
    if (!initialized_)
        return;
    xlink_stream_progress_t p{};
    xlink_runtime_stream_progress(&runtime_.value, service_.id, &p);
    auto now = steady_us();
    if (bound || cancelled_)
        advance(p);
    size_t worked{};
    checked(xlink_step(&runtime_.value, 1, &worked), "advance SDK Stream runtime");
    xlink_runtime_stream_progress(&runtime_.value, service_.id, &p);
    update(p, now);
}
std::optional<MonoTime> StreamSlot::nextWake() const {
    if (!initialized_)
        return {};
    uint64_t at{};
    if (xlink_next_deadline(&runtime_.value, &at) == XLINK_OK)
        return at;
    if (terminal_ && !job_.valid())
        return terminal_at_ + service_.hold_us + 1;
    return {};
}
xlink_status_t StreamSlot::accept(const xlink_canonical_record_t* r, MonoTime now,
                                  RecordRef record) {
    if (!initialized_ || storage_failed_)
        return XLINK_DENIED;
    auto rc = xlink_ingress(&runtime_.value, r, now, nullptr);
    if (!receiver_ && rc == XLINK_OK &&
        (r->code == XLINK_CANONICAL_STREAM_ACK || r->code == XLINK_CANONICAL_STREAM_FIN_ACK))
        row_.feedback_record = record;
    return rc;
}
void StreamSlot::cancel() {
    if (!row_.transfer || terminal_)
        return;
    cancelled_ = true;
    if (initialized_)
        xlink_runtime_stream_cancel(&runtime_.value, service_.id);
}
void StreamSlot::pause(bool paused) {
    if (!row_.transfer || terminal_)
        throw std::runtime_error("stream inactive");
    row_.paused = paused;
}
void StreamSlot::grant(uint32_t limit) {
    if (!initialized_)
        throw std::runtime_error("stream not assembled");
    checked(xlink_runtime_stream_grant(&runtime_.value, service_.id, limit),
            "grant absolute stream credit");
}
void StreamSlot::shutdown() {
    cancel();
    // Join storage work before releasing its context. Keep terminal SDK storage
    // until its inclusive replay history has expired, including explicit close.
    if (job_.valid()) {
        job_.wait();
        collect();
    }
    if (initialized_) {
        auto now = steady_us();
        xlink_runtime_stream_cancel(&runtime_.value, service_.id);
        xlink_stream_progress_t p{};
        xlink_runtime_stream_progress(&runtime_.value, service_.id, &p);
        update(p, now);
        if (job_.valid()) {
            job_.wait();
            collect();
        }
        if (initialized_) {
            auto end = terminal_at_ + service_.hold_us + 1;
            now = steady_us();
            if (end > now)
                std::this_thread::sleep_for(std::chrono::microseconds(end - now));
            // All queued storage work has completed and the terminal replay
            // window has elapsed, so the runtime has no remaining borrows.
            initialized_ = xlink_deinit(&runtime_.value) != XLINK_OK;
        }
    }
}
StreamSlot::~StreamSlot() {
    shutdown();
}
} // namespace studio
