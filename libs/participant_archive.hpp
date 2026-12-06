#pragma once
#include "studio/host.hpp"
#include <condition_variable>
#include <deque>
#include <fstream>
#include <thread>
namespace studio {
// Exactly one protocol owner enqueues. A worker owns all disk access after construction.
class ParticipantArchive {
    using Entry = std::variant<Frame, Json>;
    Recorder raw_;
    std::ofstream events_;
    std::string session_, digest_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Entry> pending_;
    std::exception_ptr error_;
    bool stopping_{};
    std::thread worker_;
    void run() noexcept;
    void offer(Entry);

  public:
    ParticipantArchive(const Path&, const Deployment&);
    ~ParticipantArchive();
    void raw(const Frame& frame) {
        offer(frame);
    }
    void event(std::string kind, uint64_t time, Json detail);
    void finish(bool complete);
};
} // namespace studio
