#pragma once
#include "studio/application/input_runner.hpp"
#include "studio/runtime/session.hpp"
#include <deque>
#include <set>
namespace studio {
struct SessionNotice {
    std::string id, mode, revision, source, state, detail;
    uint64_t received{}, dropped{};
};
struct EventBatch {
    uint64_t cursor{}, missed{};
    std::vector<RuntimeEvent> events;
};
struct InputView {
    std::string id, source;
    std::shared_ptr<const Deployment> deployment;
    std::shared_ptr<InputRunner> worker;
    Path archive;
};
// The catalog owns Host runtimes. Views hold attachments, never driver objects.
class SessionCatalog {
    struct Active {
        PortConfig port;
        std::string digest, proof;
        Path store;
        std::optional<RawGrant> raw;
        size_t users{1};
        uint64_t first{}, next{};
        std::deque<RuntimeEvent> events;
    };
    struct Input {
        SessionNotice row;
        InputView view;
    };
    mutable std::mutex guard_;
    SessionManager host_;
    std::map<SessionId, Active> active_;
    std::vector<Input> inputs_;
    std::deque<SessionNotice> terminal_;
    std::deque<InputView> recent_inputs_;
    std::deque<Json> history_;
    SessionId attachScoped(SessionConfig, const PortConfig&);
    uint64_t serial_{};
    Path next_capture_;
    void remember(SessionNotice);
    static std::string key(SessionId);

  public:
    explicit SessionCatalog(OpenPort open = open_transport_port)
        : host_(std::move(open), make_provider_wait) {}
    void armCapture(Path p) {
        std::lock_guard lock(guard_);
        next_capture_ = std::move(p);
    }
    Path pendingCapture() const {
        std::lock_guard lock(guard_);
        return next_capture_;
    }
    SessionManager& host() {
        return host_;
    }
    SessionId attach(const Deployment&, const PortConfig&, const std::string& proof,
                     const Path& store);
    SessionId attachRaw(const Deployment&, const PortConfig&, RawGrant);
    Json operations();
    SessionId attachSample(const Deployment&, const PortConfig&, uint32_t flow);
    std::vector<TransactionSnapshot> detach(SessionId);
    EventBatch events(SessionId, uint64_t after, size_t limit);
    std::pair<std::string, std::shared_ptr<InputRunner>>
    startInput(const Deployment&, std::string, Path, Path, Simulation, uint64_t, IngressIdentity);
    void poll();
    std::vector<SessionNotice> catalog() const;
    std::set<NodeIdentity> localNodes(const std::string& deploymentDigest) const;
    void stopInputs();
    std::optional<InputView> input(const std::string&) const;
    bool inputsRunning() const;
};
} // namespace studio
