#include "studio/runtime/participant.hpp"
#include "peer.hpp"
#include <atomic>
#include <chrono>
#include <thread>
#include <xlink/transport/tx.h>

namespace studio {
namespace {
using Clock = std::chrono::steady_clock;
std::atomic_uint64_t next_session{1};
class SteadyClock final : public IRuntimeClock {
    const Clock::time_point epoch_{Clock::now()};

  public:
    MonoTime now() const override {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - epoch_).count();
    }
    void wait_until(MonoTime until) override {
        std::this_thread::sleep_until(epoch_ + std::chrono::microseconds(until));
    }
};
struct Owner {
    ITransportPort& port;
    xlink_transport_tx_t tx{};
    xlink_transport_tx_slot_t slot{};
    xlink_transport_tx_lane_t lane{};
    xlink_transport_tx_config_t config{};
    std::array<uint8_t, XLINK_TRANSPORT_FD_MTU> frame_buffer{};
    Bytes copied, encoded;
    IRuntimeClock& clock;
    IngressIdentity ingress;
    PublicationSummary result;
    bool busy{};
    uint64_t generation{next_session.fetch_add(1)};
    std::optional<xlink_status_t> released;

    explicit Owner(ITransportPort& p, IngressIdentity input, const Peer& peer,
                   const SamplePublication& cfg, IRuntimeClock& time)
        : port(p), copied(peer.lane.max_record), encoded(peer.lane.max_record), clock(time),
          ingress(input) {
        lane.can_id = peer.binding.can;
        lane.generation = peer.binding.generation;
        lane.max_record = peer.lane.max_record;
        lane.max_lifetime_us = cfg.lifetime_us;
        lane.residence_us = cfg.residence_us;
        lane.period_us = cfg.period_us;
        lane.burst = 1;
        lane.mode = peer.lane.mode;
        slot.copy_data = copied.data();
        slot.copy_capacity = uint16_t(copied.size());
        config = {&lane,
                  &slot,
                  1,
                  1,
                  frame_buffer.data(),
                  uint8_t(frame_buffer.size()),
                  [](void* self) { return static_cast<Owner*>(self)->now(); },
                  this,
                  offer,
                  this};
        checked(xlink_transport_tx_init(&tx, &config), "initialize transmit lane");
    }
    ~Owner() {
        // Current ports copy synchronously. Cancel any unsent SDK copy if a
        // host operation unwinds before the normal drain.
        if (tx.config) {
            xlink_transport_tx_stop(&tx, 0, lane.generation);
            size_t processed{};
            xlink_transport_tx_step(&tx, 16, &processed);
            xlink_transport_tx_deinit(&tx);
        }
    }
    MonoTime now() const {
        return clock.now();
    }
    MonoTime deadline{};
    static xlink_transport_offer_t offer(void* self, const xlink_transport_frame_t* input,
                                         xlink_transport_ticket_t sdk_ticket) noexcept try {
        auto& owner = *static_cast<Owner*>(self);
        Frame frame;
        frame.can = input->can_id;
        frame.size = input->size;
        frame.dlc = dlc_for_size(input->size);
        frame.ingress = owner.ingress;
        if (input->flags & XLINK_TRANSPORT_FD)
            frame.flags |= FD;
        std::copy_n(input->data, input->size, frame.data.begin());
        auto status =
            owner.port
                .submit(frame, {owner.generation, sdk_ticket.serial}, owner.now(), owner.deadline)
                .status;
        switch (status) {
        case SubmitStatus::DriverAccepted:
            ++owner.result.driver_accepted;
            return XLINK_TRANSPORT_COPIED;
        case SubmitStatus::Busy:
            owner.busy = true;
            return XLINK_TRANSPORT_BUSY;
        default:
            return XLINK_TRANSPORT_FAILED;
        }
    } catch (...) {
        return XLINK_TRANSPORT_FAILED;
    }
    static void release(void* self, xlink_status_t outcome) {
        static_cast<Owner*>(self)->released = outcome;
    }
    void step() {
        size_t processed{};
        checked(xlink_transport_tx_step(&tx, 16, &processed), "step transmit lane");
    }
    void stop() {
        xlink_transport_tx_stop(&tx, 0, lane.generation);
        while (!xlink_transport_tx_drained(&tx, 0))
            step();
        checked(xlink_transport_tx_deinit(&tx), "deinitialize transmit lane");
    }
    void wait_until(MonoTime wake, const EmitFrame& emit) {
        port.poll(emit, now(), 32);
        auto current = now();
        if (current < wake)
            clock.wait_until(std::min(wake, current + 1000));
    }
};
} // namespace

PublicationSummary publish_sample(const Deployment& d, IngressIdentity ingress,
                                  ITransportPort& port, const SamplePublication& cfg,
                                  const EmitFrame& emit, IRuntimeClock* clock) {
    d.resolve(ingress);
    const auto& flow = d.flow(cfg.flow);
    const auto* schema = d.schema(flow);
    auto binding = std::find_if(d.bindings.begin(), d.bindings.end(), [&](const ChannelBinding& b) {
        return b.flow == flow.id && b.interface == ingress.interface;
    });
    if (binding != d.bindings.end() &&
        std::count_if(d.bindings.begin(), d.bindings.end(), [&](const ChannelBinding& b) {
            return b.flow == flow.id && b.interface == ingress.interface;
        }) != 1)
        throw std::invalid_argument("sample publication requires an unambiguous channel");
    if (!schema || flow.kind != "SAMPLE" || binding == d.bindings.end() ||
        cfg.payload.size() != schema->size || !cfg.count || !cfg.period_us || !cfg.lifetime_us ||
        !cfg.residence_us)
        throw std::invalid_argument("sample publication does not match the deployment");

    Peer peer(flow, *schema, *binding, true, nullptr, nullptr);
    SteadyClock steady;
    Owner owner(port, ingress, peer, cfg, clock ? *clock : steady);
    auto next_release = owner.now();
    for (uint32_t sequence = 0; sequence < cfg.count; ++sequence) {
        while (owner.now() < next_release)
            owner.wait_until(next_release, emit);
        auto start = owner.now();
        owner.deadline = start + cfg.lifetime_us;
        xlink_kernel_message_t message{};
        message.source_generation = flow.source.generation;
        message.target_generation = flow.destination.generation;
        message.sequence = cfg.sequence + sequence;
        message.data = cfg.payload.data();
        message.size = uint16_t(cfg.payload.size());
        uint16_t length{};
        auto outcome = xlink_transport_endpoint_encode(
            &peer.endpoint, binding->can, binding->generation, &message, 0, start,
            owner.encoded.data(), owner.encoded.size(), &length);
        xlink_transport_tx_record_t record{owner.encoded.data(), length,         owner.deadline,
                                           XLINK_TRANSPORT_COPY, Owner::release, &owner};
        if (outcome == XLINK_OK) {
            outcome = xlink_transport_tx_submit(&owner.tx, 0, binding->generation, &record);
            while (outcome == XLINK_BUSY) {
                owner.wait_until(std::min(owner.deadline, owner.now() + 1000), emit);
                outcome = xlink_transport_tx_submit(&owner.tx, 0, binding->generation, &record);
            }
        }
        if (outcome != XLINK_OK) {
            owner.result.error = status_name(outcome);
            break;
        }
        owner.released.reset();
        do {
            owner.step();
            if (owner.released)
                break;
            auto now = owner.now();
            uint64_t wake;
            if (owner.busy) {
                owner.wait_until(std::min(owner.deadline, now + 1000), emit);
                owner.busy = false;
                xlink_transport_tx_writable(&owner.tx, 0, binding->generation);
            } else if (xlink_transport_tx_next(&owner.tx, now, &wake)) {
                owner.wait_until(wake, emit);
            }
        } while (!owner.released);
        if (*owner.released != XLINK_OK) {
            owner.result.error = status_name(*owner.released);
            break;
        }
        ++owner.result.locally_released;
        next_release = start + cfg.period_us;
        owner.port.poll(emit, owner.now(), 32);
    }
    owner.stop();
    port.stopIngress();
    auto until = owner.now() + cfg.lifetime_us;
    auto drain = port.drain();
    while (drain == DrainStatus::Pending && owner.now() < until) {
        owner.clock.wait_until(std::min(until, owner.now() + 1000));
        drain = port.drain();
    }
    if (drain == DrainStatus::Drained) {
        try {
            port.close();
        } catch (const std::exception& e) {
            if (!owner.result.error)
                owner.result.error = e.what();
        }
    } else if (!owner.result.error) {
        owner.result.error = "driver_drain_unconfirmed";
    }
    return owner.result;
}
} // namespace studio
