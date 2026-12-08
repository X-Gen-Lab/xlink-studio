#pragma once
#include "peer.hpp"
#include "studio/runtime/component.hpp"
#include "studio/runtime/session.hpp"
#include <xlink/bindings/can/tx.h>

namespace studio {
using Now = std::function<MonoTime()>;
struct TicketSource {
    uint64_t generation, serial{};
};
class SampleLane final : public IRuntimeComponent {
  public:
    SampleLane(const Deployment&, IngressIdentity, ITransportPort&, const SamplePublication&, Now,
               TicketSource&, std::function<void(FrameHandoff)>);
    ~SampleLane() override;
    SampleLane(const SampleLane&) = delete;
    void begin(SamplePublication);
    bool step(MonoTime now, size_t work_budget) override;
    const PublicationSummary& result() const {
        return result_;
    }
    void quiesce() override;
    std::optional<MonoTime> nextWake() const override;
    bool waitingWritable() const;

  private:
    Peer peer_;
    ITransportPort& port_;
    IngressIdentity ingress_;
    Now now_;
    TicketSource& tickets_;
    std::function<void(FrameHandoff)> evidence_;
    xlink_transport_tx_t tx_{};
    xlink_transport_tx_slot_t slot_{};
    xlink_transport_tx_lane_t lane_{};
    xlink_transport_tx_config_t config_{};
    std::array<uint8_t, XLINK_TRANSPORT_FD_MTU> frame_{};
    Bytes copied_, encoded_;
    std::optional<SamplePublication> request_;
    PublicationSummary result_;
    std::optional<xlink_status_t> released_;
    MonoTime deadline_{}, retry_{}, last_admit_{}, last_access_{};
    bool admitted_{}, blocked_{};
    static xlink_transport_offer_t offer(void*, const xlink_transport_frame_t*,
                                         xlink_transport_ticket_t) noexcept;
    static void release(void*, xlink_status_t);
    static xlink_status_t send(void*, const xlink_canonical_record_t*, uint64_t) noexcept;
    xlink_status_t submit(MonoTime);
    bool cancel(std::string reason);
};
MonoTime steady_us();
uint64_t new_session_id();
} // namespace studio
