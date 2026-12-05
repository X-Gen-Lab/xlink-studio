#pragma once
#include "studio/runtime/transport_port.hpp"
#include "studio/services/topology.hpp"
#include <xlink/bindings/can/frame.h>
#include <xlink/codec/canonical.h>

namespace studio {
// Single owner. Driver submissions synchronously copy the frame. Local adoption
// borrows the record for the callback only; callbacks must not reenter this owner.
class NetworkRouter {
  public:
    using Offer = std::function<SubmitStatus(const Frame&, MonoTime)>;
    using Adopt = std::function<xlink_status_t(const xlink_canonical_record_t&, MonoTime)>;
    NetworkRouter(std::shared_ptr<const NetworkPlan>, StationId, MonoTime start, Offer, Adopt);
    ~NetworkRouter();
    NetworkRouter(const NetworkRouter&) = delete;
    void bind(uint16_t channel, uint64_t generation, const xlink_transport_barrier_t&, MonoTime);
    void closeChannel(uint16_t channel, MonoTime);
    xlink_status_t originate(const xlink_canonical_record_t&, uint8_t hops, MonoTime deadline,
                             MonoTime);
    xlink_status_t feed(const Frame&, MonoTime, bool& consumed);
    void step(MonoTime);
    std::optional<MonoTime> nextWake() const;
    Json snapshot() const;

  private:
    struct State;
    std::unique_ptr<State> s_;
};
struct NetworkExperiment {
    uint16_t service{}, group{};
    Bytes payload;
    std::string authorization;
    bool drop_first_response{};
};
Json run_network_lab(const Deployment&, const NetworkExperiment&, Recorder* capture = nullptr);
} // namespace studio
