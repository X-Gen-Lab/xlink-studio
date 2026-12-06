#pragma once
#include "../runner.hpp"
#include "studio/runtime/session.hpp"
#include <deque>
namespace ui {
struct SessionNotice {
    std::string id, mode, revision, source, state, detail;
    uint64_t received{}, dropped{};
};
struct EventBatch {
    uint64_t cursor{}, missed{};
    std::vector<studio::RuntimeEvent> events;
};
struct InputView {
    std::string id, source;
    std::shared_ptr<const studio::Deployment> deployment;
    std::shared_ptr<Runner> worker;
    studio::Path archive;
};
// The catalog owns Host runtimes. Views hold attachments, never driver objects.
class SessionController {
    struct Active {
        studio::PortConfig port;
        std::string digest, proof;
        studio::Path store;
        std::optional<studio::RawGrant> raw;
        size_t users{1};
        uint64_t first{}, next{};
        std::deque<studio::RuntimeEvent> events;
    };
    struct Input {
        SessionNotice row;
        InputView view;
    };
    mutable std::mutex guard_;
    studio::SessionManager host_;
    std::map<studio::SessionId, Active> active_;
    std::vector<Input> inputs_;
    std::deque<SessionNotice> terminal_;
    std::deque<studio::Json> history_;
    studio::SessionId attachScoped(studio::SessionConfig, const studio::PortConfig&);
    uint64_t serial_{};
    studio::Path next_capture_;
    void remember(SessionNotice);
    static std::string key(studio::SessionId);

  public:
    explicit SessionController(studio::OpenPort open = studio::open_transport_port)
        : host_(std::move(open), studio::make_provider_wait) {}
    void armCapture(studio::Path p) {
        std::lock_guard lock(guard_);
        next_capture_ = std::move(p);
    }
    studio::Path pendingCapture() const {
        std::lock_guard lock(guard_);
        return next_capture_;
    }
    studio::SessionManager& host() {
        return host_;
    }
    studio::SessionId attach(const studio::Deployment&, const studio::PortConfig&,
                             const std::string& proof, const studio::Path& store);
    studio::SessionId attachRaw(const studio::Deployment&, const studio::PortConfig&,
                                studio::RawGrant);
    studio::Json operations();
    studio::SessionId attachSample(const studio::Deployment&, const studio::PortConfig&,
                                   uint32_t flow);
    std::vector<studio::TransactionSnapshot> detach(studio::SessionId);
    EventBatch events(studio::SessionId, uint64_t after, size_t limit);
    std::pair<std::string, std::shared_ptr<Runner>> startInput(const studio::Deployment&,
                                                               std::string, studio::Path,
                                                               studio::Path, studio::Simulation,
                                                               uint64_t, studio::IngressIdentity);
    void poll();
    std::vector<SessionNotice> catalog() const;
    void stopInputs();
    std::optional<InputView> input(const std::string&) const;
    bool inputsRunning() const;
};
} // namespace ui
