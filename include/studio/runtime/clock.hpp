#pragma once
#include <cstdint>

namespace studio {
using MonoTime = uint64_t;

// The scheduler and port deadlines use microseconds from one monotonic epoch.
class IRuntimeClock {
  public:
    virtual ~IRuntimeClock() = default;
    virtual MonoTime now() const = 0;
    virtual void wait_until(MonoTime) = 0;
};

class VirtualClock final : public IRuntimeClock {
  public:
    MonoTime now() const override {
        return time_;
    }
    void wait_until(MonoTime until) override {
        if (until > time_)
            time_ = until;
    }

  private:
    MonoTime time_{};
};
} // namespace studio
