#pragma once
#include "studio/runtime/transport_port.hpp"

namespace studio {
struct SamplePublication {
    uint32_t flow{};
    uint32_t sequence{};
    uint32_t count{1};
    uint32_t period_us{10000};
    uint32_t lifetime_us{100000};
    uint32_t residence_us{};
    Bytes payload;
};
struct PublicationSummary {
    uint32_t locally_released{};
    uint64_t driver_accepted{};
    std::optional<std::string> error;
};

// Runs on the single owner of port. RX frames are forwarded as observations.
// The deadline is exclusive. Release outcomes describe the sender only. The caller
// owns port lifetime, including isolation after an unconfirmed drain. Live
// sessions use SessionManager to own the full open/drain/close sequence.
PublicationSummary publish_sample(const Deployment&, IngressIdentity, ITransportPort&,
                                  const SamplePublication&, const EmitFrame&,
                                  IRuntimeClock* = nullptr);
} // namespace studio
