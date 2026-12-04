#pragma once
#include "studio/host.hpp"
#include "studio/runtime/clock.hpp"
#include <memory>

namespace studio {

enum class PortMode { Observer, Participant };
enum class SubmitStatus { DriverAccepted, Busy, Denied, Expired, Failed };
enum class DrainStatus { Drained, Pending, Faulted };

struct PortConfig {
    std::string source;
    IngressIdentity ingress;
    PortMode mode{PortMode::Observer};
    std::optional<NodeIdentity> local_node;
};
struct TxTicket {
    uint64_t session_generation{};
    uint64_t serial{};
    auto operator<=>(const TxTicket&) const = default;
};
struct SubmitResult {
    TxTicket ticket;
    SubmitStatus status;
};
struct PortCapabilities {
    bool tx_completion{};
    bool observes_hardware_timestamp{};
};

// The session owner opens, polls, submits and closes a port on a single thread.
// Submit may read frame storage only until it returns. DriverAccepted proves
// local handoff. Drain concerns outstanding driver access to owned buffers.
class ITransportPort {
  public:
    virtual ~ITransportPort() = default;
    virtual PortCapabilities capabilities() const = 0;
    virtual SubmitResult submit(const Frame&, TxTicket, MonoTime now, MonoTime deadline) = 0;
    virtual void poll(const EmitFrame&, MonoTime now, size_t budget) = 0;
    // Register owner wakeups for callback-backed ports. Descriptor-backed ports
    // expose their poll handle instead. Neither path invokes protocol code.
    virtual void setWake(std::function<void()>) {}
    virtual int descriptor() const {
        return -1;
    }
    virtual bool writable() const = 0;
    virtual void stopIngress() = 0;
    virtual DrainStatus drain() = 0;
    virtual void close() = 0;
};

std::unique_ptr<ITransportPort> open_transport_port(const PortConfig&);

struct VirtualPortPair {
    std::unique_ptr<ITransportPort> first, second;
};
VirtualPortPair make_virtual_can_pair(PortConfig first, PortConfig second, size_t queue_capacity);

} // namespace studio
