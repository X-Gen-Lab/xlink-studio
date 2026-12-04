#include "studio/runtime/session.hpp"
#include <chrono>
#include <condition_variable>
#ifdef __linux__
#include <cerrno>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#endif
namespace studio {
namespace {
class SystemWait final : public IOwnerWait {
#ifdef __linux__
    int event_{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};

  public:
    SystemWait() {
        if (event_ < 0)
            throw std::system_error(errno, std::generic_category(), "owner eventfd");
    }
    ~SystemWait() override {
        ::close(event_);
    }
    void notify() override {
        uint64_t one = 1;
        while (::write(event_, &one, sizeof(one)) < 0 && errno == EINTR) {
        }
    }
    void wait(std::optional<MonoTime> delay, std::span<const PortInterest> interests) override {
        std::vector<pollfd> fds{{ event_, POLLIN, 0 }};
        for (const auto& i : interests)
            fds.push_back({i.fd, short(POLLIN | (i.writable ? POLLOUT : 0)), 0});
        timespec timeout{};
        if (delay) {
            timeout.tv_sec = *delay / 1000000;
            timeout.tv_nsec = (*delay % 1000000) * 1000;
        }
        if (ppoll(fds.data(), fds.size(), delay ? &timeout : nullptr, nullptr) < 0 &&
            errno != EINTR)
            throw std::system_error(errno, std::generic_category(), "owner poll");
        if (fds.front().revents) {
            uint64_t count;
            while (::read(event_, &count, sizeof(count)) < 0 && errno == EINTR) {
            }
        }
    }
#else
    std::mutex mutex_;
    std::condition_variable condition_;
    bool pending_{};

  public:
    void notify() override {
        std::lock_guard lock(mutex_);
        pending_ = true;
        condition_.notify_one();
    }
    void wait(std::optional<MonoTime> delay, std::span<const PortInterest>) override {
        std::unique_lock lock(mutex_);
        auto ready = [&] { return pending_; };
        if (delay)
            condition_.wait_for(lock, std::chrono::microseconds(*delay), ready);
        else
            condition_.wait(lock, ready);
        pending_ = false;
    }
#endif
};
} // namespace
std::unique_ptr<IOwnerWait> make_system_wait() {
    return std::make_unique<SystemWait>();
}
} // namespace studio
