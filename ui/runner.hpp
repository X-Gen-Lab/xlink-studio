#pragma once
#include "studio/providers.hpp"
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
namespace ui {
using namespace studio;
class Runner {
    mutable std::mutex mutex_;
    std::deque<Observation> pending_;
    std::string final_, outcome_;
    std::jthread worker_;

  public:
    std::atomic_bool paused{}, running{}, failed{};
    void requestStop() {
        if (worker_.joinable())
            worker_.request_stop();
    }
    std::string result() const {
        std::lock_guard lock(mutex_);
        return outcome_;
    }
    std::atomic_uint steps{}, speed{1};
    std::atomic_uint64_t omitted{}, seen{}, rx{}, local{}, driver_loss{}, protocol_gaps{};
    ~Runner() {
        stop();
    }
    void stop() {
        if (worker_.joinable()) {
            worker_.request_stop();
            worker_.join();
        }
    }
    void clear() {
        stop();
        std::lock_guard lock(mutex_);
        pending_.clear();
        final_.clear();
        failed = false;
        outcome_.clear();
        omitted = 0;
        seen = 0;
        rx = local = driver_loss = protocol_gaps = 0;
        paused = false;
        steps = 0;
    }
    void drain(std::deque<Observation>& dest, std::string& note) {
        std::lock_guard lock(mutex_);
        pending_.swap(dest);
        note.swap(final_);
    }
    void start(Deployment deployment, std::string source, Path file, Path capture,
               Simulation simulation, uint64_t seek = 0, IngressIdentity ingress = {}) {
        clear();
        running = true;
        worker_ = std::jthread([=, this](std::stop_token stop) {
            std::string result = "会话已结束";
            try {
                std::unique_ptr<Replay> reader;
                std::unique_ptr<Recorder> writer;
                if (source == "replay")
                    reader = std::make_unique<Replay>(file);
                if (!capture.empty())
                    writer = std::make_unique<Recorder>(capture, deployment, source);
                uint64_t threshold = seek;
                bool first = true;
                Session session(
                    deployment,
                    [&](const Observation& o) {
                        if (o.raw.us < threshold)
                            return;
                        ++seen;
                        if (o.raw.flags & Gap)
                            driver_loss += o.raw.lost;
                        else if (!(o.raw.flags & Tick)) {
                            if (o.raw.flags & (LocalTx | LocalEcho))
                                ++local;
                            else
                                ++rx;
                        }
                        if (o.state == "gap" && !(o.raw.flags & Gap))
                            ++protocol_gaps;
                        std::lock_guard lock(mutex_);
                        if (pending_.size() >= 2048) {
                            pending_.pop_front();
                            ++omitted;
                        }
                        pending_.push_back(o);
                    },
                    writer.get());
                uint64_t last_time = seek;
                auto submit = [&](const Frame& frame) {
                    if (stop.stop_requested())
                        return false;
                    if (source == "virtual" || source == "replay") {
                        if (first && source == "replay") {
                            threshold = seek > UINT64_MAX - frame.us ? UINT64_MAX : frame.us + seek;
                            last_time = threshold;
                        }
                        first = false;
                        if (frame.us >= threshold) {
                            auto wait = frame.us >= last_time ? frame.us - last_time : 0;
                            while (!stop.stop_requested()) {
                                if (paused) {
                                    if (steps.load() && steps.fetch_sub(1) > 0)
                                        break;
                                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                    continue;
                                }
                                if (!wait)
                                    break;
                                auto slice = std::min<uint64_t>(wait, 5000 * speed.load());
                                std::this_thread::sleep_for(
                                    std::chrono::microseconds(slice / speed.load()));
                                wait -= slice;
                            }
                        }
                        last_time = std::max(threshold, frame.us);
                    }
                    if (stop.stop_requested())
                        return false;
                    session.process(frame);
                    return true;
                };
                if (reader) {
                    while (!stop.stop_requested()) {
                        auto f = reader->next();
                        if (!f)
                            break;
                        if (!submit(*f))
                            break;
                    }
                    if (!stop.stop_requested())
                        result = reader->info().complete ? "回放完成"
                                                         : "已恢复完整记录块 · 会话末尾不完整";
                } else if (source == "virtual")
                    simulate(deployment, simulation, submit);
                else {
                    acquire(
                        source, 0,
                        [&](Frame f) {
                            f.ingress = ingress;
                            return submit(f);
                        },
                        [&] { return stop.stop_requested(); });
                }

                if (writer)
                    writer->finish();
            } catch (const std::exception& e) {
                failed = true;
                result = e.what();
            }
            {
                std::lock_guard lock(mutex_);
                outcome_ = result;
                final_ = std::move(result);
            }
            running = false;
        });
    }
};
} // namespace ui
