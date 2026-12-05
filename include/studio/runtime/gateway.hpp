#pragma once
#include "studio/services/topology.hpp"
#include <xlink/network/gateway.h>

namespace studio {
// Each local installation retains the complete proxy graph. Its two delivery
// engines, owner clock and authorization callback live through close().
struct GatewayAttachment {
    uint16_t upstream_service{};
    xlink_delivery_t *upstream{}, *downstream{};
    xlink_delivery_binding_t *incoming{}, *outgoing{};
    uint8_t incoming_index{}, outgoing_index{};
};
using ProxyAdmission = std::function<std::optional<uint64_t>(
    const ProxyRule&, xlink_delivery_token_t, std::span<const uint8_t>, uint64_t)>;
class GatewayRuntime {
  public:
    GatewayRuntime(std::shared_ptr<const NetworkPlan>, std::vector<GatewayAttachment>,
                   std::function<uint64_t()> clock, ProxyAdmission);
    GatewayRuntime(const GatewayRuntime&) = delete;
    ~GatewayRuntime();
    void start(); // after initializing the attached delivery engines
    void step();
    bool close(); // BUSY requires continued owner steps on both legs
    Json associations() const;
    std::optional<uint64_t> nextWake() const;

  private:
    struct State;
    std::unique_ptr<State> s_;
};
} // namespace studio
