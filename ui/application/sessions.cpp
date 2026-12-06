#include "sessions.hpp"
namespace ui {
using namespace studio;
namespace {
std::string stateName(SessionState s) {
    switch (s) {
    case SessionState::Open:
        return "Open";
    case SessionState::Starting:
        return "Starting";
    case SessionState::Running:
        return "Running";
    case SessionState::Stopping:
        return "Stopping";
    case SessionState::Closed:
        return "Closed";
    case SessionState::Faulted:
        return "Faulted";
    }
    return "Unknown";
}
} // namespace
std::string SessionController::key(SessionId id) {
    return "participant/" + std::to_string(id);
}
void SessionController::remember(SessionNotice row) {
    if (terminal_.size() == 128)
        terminal_.pop_front();
    terminal_.push_back(std::move(row));
}
SessionId SessionController::attach(const Deployment& d, const PortConfig& port,
                                    const std::string& proof, const Path& store) {
    if (port.mode != PortMode::Participant || !port.local_node || port.source.empty() ||
        proof.empty())
        throw std::invalid_argument(
            "Participant requires a port, node identity and isolation evidence");
    auto digest = content_digest(d.document);
    auto database = std::filesystem::absolute(store.empty() ? default_generation_store() : store)
                        .lexically_normal();
    std::lock_guard lock(guard_);
    for (auto& [id, a] : active_)
        if (!a.raw && a.port.source == port.source && a.port.ingress == port.ingress &&
            a.port.local_node == port.local_node && a.digest == digest && a.proof == proof &&
            a.store == database && host_.inspect(id).state == SessionState::Running) {
            if (!next_capture_.empty())
                throw std::invalid_argument(
                    "Stop the existing session before starting a new recording");
            ++a.users;
            return id;
        }
    SessionConfig cfg{
        DeploymentSnapshot(d), {port}, 32, 1024, TransactionActivation{database, proof}};
    cfg.capture = next_capture_;
    auto id = host_.open(std::move(cfg));
    try {
        host_.start(id);
        next_capture_.clear();
        active_.emplace(id, Active{port, digest, proof, database});
    } catch (const std::exception& e) {
        remember({key(id), "Participant", digest, port.source, "Faulted", e.what()});
        host_.close(id);
        throw;
    }
    return id;
}
SessionId SessionController::attachRaw(const Deployment& d, const PortConfig& port,
                                       RawGrant grant) {
    SessionConfig cfg{DeploymentSnapshot(d), {port}};
    cfg.raw = grant;
    return attachScoped(std::move(cfg), port);
}
SessionId SessionController::attachSample(const Deployment& d, const PortConfig& port,
                                          uint32_t flow) {
    SessionConfig cfg{DeploymentSnapshot(d), {port}};
    cfg.sample_flow = flow;
    return attachScoped(std::move(cfg), port);
}
SessionId SessionController::attachScoped(SessionConfig cfg, const PortConfig& port) {
    std::lock_guard lock(guard_);
    cfg.capture = next_capture_;
    auto grant = cfg.raw;
    auto digest = content_digest(cfg.deployment.get().document);
    auto id = host_.open(std::move(cfg));
    try {
        host_.start(id);
        next_capture_.clear();
        active_.emplace(id, Active{port, digest, {}, {}, grant});
    } catch (const std::exception& e) {
        remember({key(id), "Participant", digest, port.source, "Faulted", e.what()});
        host_.close(id);
        throw;
    }
    return id;
}
std::vector<TransactionSnapshot> SessionController::detach(SessionId id) {
    std::unique_lock lock(guard_);
    auto it = active_.find(id);
    if (it == active_.end())
        return {};
    if (--it->second.users)
        return host_.transactions(id);
    auto a = std::move(it->second);
    active_.erase(it);
    lock.unlock();
    host_.stop(id);
    auto result = host_.transactions(id);
    auto transfers = host_.transfers(id);
    auto s = host_.inspect(id);
    host_.close(id);
    lock.lock();
    auto retain = [&](std::string kind, Json row) {
        if (history_.size() == 512)
            history_.pop_front();
        history_.push_back({{"session", key(id)},
                            {"deployment", a.digest},
                            {"kind", kind},
                            {"evidence", std::move(row)}});
    };
    for (auto& t : result)
        retain("Transaction", t.json());
    for (auto& t : transfers)
        retain("Stream", t.json());
    remember({key(id), "Participant", a.digest, a.port.source, stateName(s.state), s.error,
              s.received, s.event_drops});
    return result;
}
EventBatch SessionController::events(SessionId id, uint64_t after, size_t limit) {
    std::lock_guard lock(guard_);
    auto& a = active_.at(id);
    EventBatch batch;
    batch.missed = a.first > after ? a.first - after : 0;
    batch.cursor = std::max(a.first, std::min(after, a.next));
    while (batch.cursor < a.next && batch.events.size() < limit)
        batch.events.push_back(a.events[batch.cursor++ - a.first]);
    return batch;
}
std::pair<std::string, std::shared_ptr<Runner>>
SessionController::startInput(const Deployment& d, std::string source, Path replay, Path capture,
                              Simulation sim, uint64_t seek, IngressIdentity ingress) {
    auto w = std::make_shared<Runner>();
    std::lock_guard lock(guard_);
    if (inputs_.size() >= 16)
        throw std::runtime_error("Input session limit reached");
    auto mode = source == "virtual" ? "Simulator" : source == "replay" ? "Replay" : "Observer";
    auto id = "input/" + std::to_string(++serial_);
    if (source == "replay" && !capture.empty())
        throw std::invalid_argument("Replay is read-only");
    w->start(d, source, replay, capture, sim, seek, ingress);
    if (!capture.empty() && capture == next_capture_)
        next_capture_.clear();
    inputs_.push_back({{id,
                        mode,
                        content_digest(d.document),
                        source == "replay" ? replay.string() : source,
                        "Running",
                        {}},
                       {id, source, std::make_shared<const Deployment>(d), w,
                        source == "replay" ? replay : capture}});
    return {id, w};
}
void SessionController::poll() {
    std::unique_lock lock(guard_, std::try_to_lock);
    if (!lock.owns_lock())
        return;
    for (auto& [id, a] : active_)
        for (auto& event : host_.takeEvents(id, 256)) {
            if (a.events.size() == 1024) {
                a.events.pop_front();
                ++a.first;
            }
            a.events.push_back(std::move(event));
            ++a.next;
        }
    for (auto i = inputs_.begin(); i != inputs_.end();) {
        auto& r = i->row;
        r.received = i->view.worker->seen;
        r.dropped = i->view.worker->omitted;
        if (i->view.worker->running) {
            ++i;
            continue;
        }
        r.state = i->view.worker->failed ? "Faulted" : "Closed";
        r.detail = i->view.worker->result();
        remember(r);
        i = inputs_.erase(i);
    }
}
std::vector<SessionNotice> SessionController::catalog() const {
    std::lock_guard lock(guard_);
    std::vector<SessionNotice> rows(terminal_.begin(), terminal_.end());
    for (auto& item : inputs_)
        rows.push_back(item.row);
    for (auto& [id, a] : active_) {
        auto s = host_.inspect(id);
        rows.push_back({key(id), "Participant", a.digest, a.port.source, stateName(s.state),
                        s.error, s.received, s.event_drops});
    }
    return rows;
}
Json SessionController::operations() {
    std::lock_guard lock(guard_);
    Json out = history_;
    for (const auto& [id, a] : active_) {
        for (auto& t : host_.transactions(id))
            out.push_back({{"session", key(id)},
                           {"deployment", a.digest},
                           {"kind", "Transaction"},
                           {"evidence", t.json()}});
        for (auto& t : host_.transfers(id))
            out.push_back({{"session", key(id)},
                           {"deployment", a.digest},
                           {"kind", "Stream"},
                           {"evidence", t.json()}});
    }
    return out;
}
std::optional<InputView> SessionController::input(const std::string& id) const {
    std::lock_guard lock(guard_);
    for (const auto& i : inputs_)
        if (i.row.id == id)
            return i.view;
    return {};
}
void SessionController::stopInputs() {
    std::lock_guard lock(guard_);
    for (auto& i : inputs_)
        i.view.worker->requestStop();
}
bool SessionController::inputsRunning() const {
    std::lock_guard lock(guard_);
    return std::any_of(inputs_.begin(), inputs_.end(),
                       [](auto& i) { return i.view.worker->running.load(); });
}
} // namespace ui
