#pragma once
#include "application_runtime.hpp"
#include "studio/runtime/network.hpp"
#include "studio/services/transaction.hpp"
#include <xlink/messaging/delivery.h>
namespace studio {
// One schema-bound M4 direction at a locally owned routed endpoint.
class RoutedEndpoint {
  public:
    using Send = std::function<xlink_status_t(const xlink_canonical_record_t&, uint64_t)>;
    RoutedEndpoint(const NetworkRpc&, bool server, uint32_t residence_us,
                   xlink_messaging_identity_t&, Send, BusinessHandler = {},
                   uint32_t handler_delay_us = 0);
    ~RoutedEndpoint();
    void start(uint64_t);
    void step(uint64_t);
    std::optional<uint64_t> next(uint64_t) const;
    xlink_status_t ingress(const xlink_canonical_record_t&, uint64_t);
    xlink_delivery_token_t submit(const Bytes&, uint64_t deadline, uint64_t now);
    void stop(uint64_t);
    const NetworkRpc& rpc;
    const bool server;
    const Address own, remote;
    xlink_delivery_t sdk{};
    xlink_delivery_binding_t binding{};
    uint64_t executions{}, completions{};
    xlink_status_t status{XLINK_BUSY};
    uint8_t code{};
    Bytes response;
    Json snapshot() const;

  private:
    Send send_;
    BusinessHandler handler_;
    uint32_t delay_;
    mutable uint64_t now_{};
    uint64_t ready_{};
    mutable ApplicationRuntime runtime_;
    std::optional<xlink_delivery_token_t> work_, operation_;
    BusinessReply reply_;
    xlink_delivery_peer_t peer_{};
    xlink_delivery_pending_t pending_{};
    xlink_delivery_history_t history_{};
    xlink_delivery_config_t config_{};
    Bytes sent_, request_, result_;
    static xlink_status_t send(void*, const xlink_canonical_record_t*, uint64_t) noexcept;
    static xlink_status_t receive(void*, xlink_delivery_token_t, const uint8_t*, uint16_t) noexcept;
    static void complete(void*, xlink_delivery_token_t, xlink_status_t, uint8_t, const uint8_t*,
                         uint16_t) noexcept;
};
} // namespace studio
