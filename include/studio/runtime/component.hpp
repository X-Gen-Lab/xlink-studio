#pragma once
#include "studio/runtime/clock.hpp"
#include <cstddef>
#include <optional>

namespace studio {
// All methods run on the same protocol owner. step() reports local settlement.
// A missing wake means the component is waiting for external input.
class IRuntimeComponent {
  public:
    virtual ~IRuntimeComponent() = default;
    virtual bool step(MonoTime now, std::size_t work_budget) = 0;
    virtual std::optional<MonoTime> nextWake() const = 0;
    virtual void quiesce() = 0;
};
} // namespace studio
