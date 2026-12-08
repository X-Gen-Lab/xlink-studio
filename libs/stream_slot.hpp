#pragma once
#include "application_runtime.hpp"
#include "sample_lane.hpp"
#include "stream_store.hpp"
#include <condition_variable>
#include <deque>
#include <thread>
#include <xlink/messaging/stream.h>

namespace studio {
// One disk worker per participating session. Each admitted stream has at most one job.
class StreamWorker {
    std::function<void()> notify_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::packaged_task<void()>> jobs_;
    bool closing_{};
    std::thread thread_;

  public:
    explicit StreamWorker(std::function<void()> notify);
    ~StreamWorker();
    template <class F> auto post(F fn) {
        std::packaged_task<decltype(fn())()> task(std::move(fn));
        auto future = task.get_future();
        {
            std::lock_guard lock(mutex_);
            if (closing_ || jobs_.size() >= 32)
                throw std::runtime_error("storage queue full");
            jobs_.emplace_back([task = std::move(task)]() mutable { task(); });
        }
        wake_.notify_one();
        return future;
    }
};
class StreamSlot {
    const ReliableService& service_;
    StreamWorker& worker_;
    xlink_messaging_identity_t& identity_;
    xlink_messaging_send_fn send_;
    void* context_;
    bool receiver_;
    std::string deployment_;
    std::optional<uint64_t> last_incoming_;
    xlink_stream_t stream_{};
    mutable ApplicationRuntime runtime_;
    xlink_stream_config_t config_{};
    xlink_stream_receive_t sink_{write, finish};
    TransferSnapshot row_;
    Bytes buffer_, read_buffer_;
    std::shared_ptr<StreamStore> store_;
    struct Result {
        uint32_t offset{};
        Bytes data;
    };
    std::future<Result> job_;
    enum Job { None, Prepare, Read, Append, Verify, Journal } job_kind_{None};
    bool initialized_{}, cancelled_{}, auto_credit_{}, terminal_{}, journaled_{}, storage_failed_{};
    MonoTime terminal_at_{};
    static xlink_status_t write(void*, uint32_t, const uint8_t*, uint16_t) noexcept;
    static xlink_status_t finish(void*, uint32_t) noexcept;

    void advance(const xlink_stream_progress_t&);
    void update(const xlink_stream_progress_t&, MonoTime);

  public:
    StreamSlot(const Deployment&, const ReliableService&, bool receiver, StreamWorker&,
               xlink_messaging_identity_t&, xlink_messaging_send_fn, void*);
    ~StreamSlot();
    void shutdown();
    void start(uint64_t session, uint64_t transfer, TransferRequest, const Json& checkpoint,
               bool automatic_credit);
    void collect();
    void step(bool bound);
    std::optional<MonoTime> nextWake() const;
    xlink_status_t accept(const xlink_canonical_record_t*, MonoTime, RecordRef);
    void cancel();
    void pause(bool);
    void grant(uint32_t);
    const TransferSnapshot& snapshot() const {
        return row_;
    }
    bool busy() const {
        return row_.transfer &&
               (!terminal_ || initialized_ || job_.valid() || (!journaled_ && !storage_failed_));
    }
};
} // namespace studio
