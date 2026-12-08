#pragma once
#include "studio/runtime/gateway.hpp"
#include "studio/runtime/capability.hpp"
#include "studio/services/operation.hpp"
#include "studio/runtime/participant.hpp"
#include "studio/services/stream.hpp"
#include "studio/services/transaction.hpp"
#include <future>

namespace studio {
using SessionId = uint64_t;
enum class SessionState { Open, Starting, Running, Stopping, Closed, Faulted };
struct NetworkActivation {
    std::map<uint16_t, BusinessHandler> handlers;
    ProxyAdmission authorize;
};
struct RawGrant {
    InterfaceId interface{};
    NodeIdentity node;
    uint32_t can{};
    bool fd{};
};
struct SessionConfig {
    DeploymentSnapshot deployment;
    std::vector<PortConfig> ports;
    size_t command_capacity{32}, event_capacity{1024};
    std::optional<TransactionActivation> transactions;
    std::optional<NetworkActivation> routing;
    std::optional<RawGrant> raw;
    std::optional<uint32_t> sample_flow;
    Path capture;
};
struct SessionSnapshot {
    SessionId id{};
    SessionState state{SessionState::Open};
    uint64_t queued{}, refused{}, driver_accepted{}, locally_released{}, received{}, event_drops{};
    std::string error;
};
struct PortInterest {
    int fd;
    bool writable;
};
// notify() is thread safe and latched until wait(). All other calls are owner-only.
class IOwnerWait {
  public:
    virtual ~IOwnerWait() = default;
    virtual void notify() = 0;
    virtual void wait(std::optional<MonoTime> delay, std::span<const PortInterest>) = 0;
};
std::unique_ptr<IOwnerWait> make_system_wait();
std::unique_ptr<IOwnerWait> make_provider_wait(const std::vector<PortConfig>&);
using OpenPort = std::function<std::unique_ptr<ITransportPort>(const PortConfig&)>;
using OpenWait = std::function<std::unique_ptr<IOwnerWait>(const std::vector<PortConfig>&)>;
struct FrameHandoff {
    TxTicket ticket;
    InterfaceId interface;
    uint32_t flow;
    MonoTime us;
    SubmitStatus status;
    bool reliable_service{};
    bool routed{};
};
using RuntimeEvent = std::variant<Frame, FrameHandoff>;

// A manager belongs to a workspace. Each started session owns a dedicated
// thread. An ID identifies exactly one lifetime and cannot restart a closed port.
class SessionManager {
  public:
    SessionManager(OpenPort, OpenWait);
    ~SessionManager();
    SessionManager(const SessionManager&) = delete;
    SessionId open(SessionConfig);
    void start(SessionId);
    std::future<PublicationSummary> publish(SessionId, InterfaceId, SamplePublication);
    OperationId submitTransaction(SessionId, uint32_t service, Bytes, MonoTime absolute_deadline,
                                  std::string operation_key = {});
    TransactionChanges transactionChanges(SessionId, uint64_t after);
    TransactionSnapshot transaction(SessionId, OperationId);
    std::vector<TransactionSnapshot> transactions(SessionId);
    void cancelTransaction(SessionId, OperationId);
    void forgetTransaction(SessionId, OperationId);
    Json transactionServices(SessionId);
    Json networkSnapshot(SessionId);
    std::vector<OperationView> operations(SessionId);
    std::vector<CapabilityStatus> capabilities(SessionId);
    Json submitRouted(SessionId, uint16_t, const Bytes&);
    Json publishGroup(SessionId, uint16_t, const Bytes&);
    uint64_t startTransfer(SessionId, uint32_t service, TransferRequest,
                           bool automatic_credit = true);
    TransferSnapshot transfer(SessionId, uint64_t transfer);
    std::vector<TransferSnapshot> transfers(SessionId);
    void forgetTransfer(SessionId, uint64_t transfer);
    void pauseTransfer(SessionId, uint64_t transfer, bool paused);
    void cancelTransfer(SessionId, uint64_t transfer);
    void grantTransfer(SessionId, uint64_t transfer, uint32_t absolute_limit);
    void retirePeer(SessionId, NodeIdentity previous, uint64_t verified_generation);
    SubmitResult submitRaw(SessionId, InterfaceId, Frame, MonoTime deadline);
    SessionSnapshot inspect(SessionId) const;
    std::vector<RuntimeEvent> takeEvents(SessionId, size_t limit);
    void stop(SessionId);
    void close(SessionId);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace studio
