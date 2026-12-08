#pragma once
#include "studio/analysis/query.hpp"
#include <future>
namespace ui {
// One worker and one replaceable request. Completions carry their issuing revision.
class RecordQuery {
  public:
    struct Result {
        std::optional<studio::Frame> frame;
        int start{}, length{};
        std::string error;
    };

  private:
    struct Request {
        uint64_t revision, record;
        studio::Path archive;
        int start, length;
    };
    uint64_t revision_{}, running_{};
    std::optional<Request> pending_;
    std::future<Result> worker_;

  public:
    void invalidate() {
        ++revision_;
        pending_.reset();
    }
    void request(studio::Path archive, uint64_t record, int start, int length) {
        pending_ = Request{++revision_, record, std::move(archive), start, length};
    }
    std::optional<Result> poll() {
        if (worker_.valid()) {
            if (worker_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return {};
            auto result = worker_.get();
            if (running_ == revision_)
                return result;
        }
        if (auto request = std::exchange(pending_, {})) {
            running_ = request->revision;
            worker_ = std::async(std::launch::async, [r = std::move(*request)] {
                Result result{{}, r.start, r.length, {}};
                try {
                    result.frame = studio::archive_frame(r.archive, r.record);
                } catch (const std::exception& e) {
                    result.error = e.what();
                }
                return result;
            });
        }
        return {};
    }
};
} // namespace ui
