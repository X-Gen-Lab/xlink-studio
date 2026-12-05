#pragma once
#include "routed_endpoint.hpp"
#include "studio/runtime/gateway.hpp"
#include "studio/runtime/session.hpp"
#include <deque>
namespace studio {
// Construct and step only on the SessionManager protocol owner.
class LiveNetwork {
    std::shared_ptr<const NetworkPlan> plan_;
    std::map<StationId, std::unique_ptr<NetworkRouter>> routers_;
    std::map<InterfaceId, NetworkRouter*> ingress_;
    std::map<std::pair<uint16_t, bool>, std::unique_ptr<RoutedEndpoint>> legs_;
    std::unique_ptr<GatewayRuntime> gateway_;
    MonoTime barrier_{}, ready_{};
    bool bound_{};
    uint64_t drops_{}, group_count_{}, message_count_{};
    std::deque<Json> messages_;
    std::map<uint16_t, uint32_t> group_sequences_;
    std::map<InterfaceId, std::deque<Frame>> backlog_;
    xlink_status_t adopt(StationId, const xlink_canonical_record_t&, uint64_t);
    void consume(InterfaceId);

  public:
    LiveNetwork(const SessionConfig&, const NetworkActivation&, NetworkRouter::Offer,
                std::map<NodeIdentity, xlink_messaging_identity_t>&,
                std::map<std::string, uint64_t>&);
    void feed(const Frame&);
    std::optional<MonoTime> step();
    Json submit(uint16_t, const Bytes&);
    Json publishGroup(uint16_t, const Bytes&);
    Json snapshot() const;
    void close();
};
} // namespace studio
