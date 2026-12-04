#include "sample_lane.hpp"
#include <condition_variable>
#include <deque>
#include <list>
#include <map>
#include <set>
#include <thread>

namespace studio {
namespace {
struct Command {
    InterfaceId interface;
    SamplePublication request;
    std::promise<PublicationSummary> result;
};
// Reserve a slot before opening a driver. A failed final-access fence keeps
// the exact handle and configured source isolated through process exit.
struct Reservation {
    std::string source;
    PortMode mode;
    std::optional<NodeIdentity> local_node;
    bool quarantined{};
    std::unique_ptr<ITransportPort> port;
};
struct Registry {
    std::mutex mutex;
    std::list<Reservation> entries;
    static Registry& instance() {
        static auto* r = new Registry;
        return *r;
    }
    Reservation* reserve(const PortConfig& p) {
        std::lock_guard lock(mutex);
        if (entries.size() >= 256)
            throw std::runtime_error("process port capacity reached");
        const auto source =
            p.source.starts_with("qtcan://") ? p.source.substr(0, p.source.find('?')) : p.source;
        for (auto& entry : entries)
            if (entry.source == source &&
                (entry.quarantined ||
                 (entry.mode == PortMode::Participant && p.mode == PortMode::Participant &&
                  entry.local_node == p.local_node)))
                throw std::runtime_error("transport source reserved or quarantined");
        return &entries.emplace_back(Reservation{source, p.mode, p.local_node, false, {}});
    }
    void release(Reservation* entry, bool quarantine) {
        std::lock_guard lock(mutex);
        if (quarantine)
            entry->quarantined = true;
        else
            entries.remove_if([entry](auto& e) { return &e == entry; });
    }
};
struct Binding {
    Reservation* resource{};
    bool quarantine{};
    std::map<uint32_t, std::unique_ptr<SampleLane>> lanes;
    std::map<uint32_t, Command> active;
};
class Runtime {
    const SessionConfig config_;
    const OpenPort open_port_;
    const OpenWait open_wait_;
    mutable std::mutex guard_;
    std::mutex lifecycle_;
    std::condition_variable changed_;
    std::unique_ptr<IOwnerWait> wait_;
    SessionSnapshot snapshot_;
    std::deque<Command> queue_;
    std::deque<RuntimeEvent> events_;
    std::thread owner_;
    TicketSource tickets_;
    std::map<InterfaceId, Binding> ports_; // owner only
    size_t outstanding_{};
    void event(RuntimeEvent e) {
        std::lock_guard lock(guard_);
        if (auto* h = std::get_if<FrameHandoff>(&e))
            snapshot_.driver_accepted += h->status == SubmitStatus::DriverAccepted;
        else
            std::get<Frame>(e).id = ++snapshot_.received;
        if (events_.size() >= config_.event_capacity)
            ++snapshot_.event_drops;
        else
            events_.push_back(std::move(e));
    }
    void finish(Command& cmd, PublicationSummary result) {
        std::lock_guard lock(guard_);
        snapshot_.locally_released += result.locally_released;
        --outstanding_;
        cmd.result.set_value(std::move(result));
    }
    void admit(Command cmd) {
        auto& port = ports_.at(cmd.interface);
        auto flow = cmd.request.flow;
        try {
            if (port.active.contains(flow))
                throw std::runtime_error("sample lane busy");
            auto lane = port.lanes.find(flow);
            if (lane == port.lanes.end()) {
                auto next = std::make_unique<SampleLane>(
                    config_.deployment.get(), config_.deployment.get().ingress(cmd.interface),
                    *port.resource->port, cmd.request, steady_us, tickets_,
                    [this](FrameHandoff h) { event(h); });
                next->begin(std::move(cmd.request));
                port.lanes.emplace(flow, std::move(next));
            } else
                lane->second->begin(std::move(cmd.request));
            port.active.emplace(flow, std::move(cmd));
        } catch (const std::exception& e) {
            finish(cmd, {0, 0, e.what()});
        }
    }
    void loop() {
        for (;;) {
            std::deque<Command> batch;
            {
                std::lock_guard lock(guard_);
                if (snapshot_.state != SessionState::Running)
                    return;
                batch.swap(queue_);
            }
            for (auto& cmd : batch)
                admit(std::move(cmd));
            std::optional<MonoTime> wake;
            auto schedule = [&](MonoTime time) {
                if (!wake || time < *wake)
                    wake = time;
            };
            std::vector<PortInterest> interests;
            for (auto& [id, port] : ports_) {
                auto& driver = *port.resource->port;
                size_t received{};
                driver.poll(
                    [&](const Frame& frame) {
                        ++received;
                        event(frame);
                        return true;
                    },
                    steady_us(), 32);
                if (received >= 32)
                    schedule(steady_us());
                bool writable{};
                for (auto it = port.active.begin(); it != port.active.end();) {
                    auto& lane = *port.lanes.at(it->first);
                    if (lane.step(steady_us(), 16)) {
                        finish(it->second, lane.result());
                        it = port.active.erase(it);
                    } else {
                        if (auto time = lane.nextWake())
                            schedule(*time);
                        writable |= lane.waitingWritable();
                        ++it;
                    }
                }
                if (driver.descriptor() >= 0)
                    interests.push_back({driver.descriptor(), writable});
            }
            auto now = steady_us();
            if (wake && *wake <= now)
                continue;
            wait_->wait(wake ? std::optional(*wake - now) : std::nullopt, interests);
        }
    }
    std::string shutdown(std::string error) {
        auto fault = [&](std::string why) {
            if (error.empty())
                error = std::move(why);
        };
        std::deque<Command> pending;
        {
            std::lock_guard lock(guard_);
            snapshot_.state = SessionState::Stopping;
            pending.swap(queue_);
        }
        for (auto& cmd : pending)
            finish(cmd, {0, 0, "session_stopped"});
        for (auto& [id, p] : ports_) {
            for (auto& [flow, cmd] : p.active) {
                auto& lane = *p.lanes.at(flow);
                lane.quiesce();
                finish(cmd, lane.result());
            }
            p.active.clear();
            p.lanes.clear();
            if (!p.resource)
                continue;
            auto& driver = p.resource->port;
            if (driver)
                try {
                    driver->stopIngress();
                } catch (const std::exception& e) {
                    p.quarantine = true;
                    fault(e.what());
                }
        }
        const auto deadline = steady_us() + 2000000;
        for (auto& [id, p] : ports_) {
            if (!p.resource)
                continue;
            auto& driver = p.resource->port;
            if (driver && !p.quarantine)
                try {
                    auto drain = driver->drain();
                    while (drain == DrainStatus::Pending && steady_us() < deadline) {
                        wait_->wait(1000, {});
                        drain = driver->drain();
                    }
                    driver->setWake({});
                    if (drain != DrainStatus::Drained)
                        throw std::runtime_error("driver_drain_unconfirmed");
                    driver->close();
                } catch (const std::exception& e) {
                    p.quarantine = true;
                    fault(e.what());
                }
            Registry::instance().release(p.resource, p.quarantine);
        }
        ports_.clear();
        return error;
    }
    void run() {
        std::string error;
        try {
            auto waiter = open_wait_(config_.ports);
            if (!waiter)
                throw std::runtime_error("missing owner wait");
            {
                std::lock_guard lock(guard_);
                wait_ = std::move(waiter);
            }
            for (auto& cfg : config_.ports) {
                auto& p = ports_[cfg.ingress.interface];
                p.resource = Registry::instance().reserve(cfg);
                auto& driver = p.resource->port;
                driver = open_port_(cfg);
                if (!driver)
                    throw std::runtime_error("missing transport port");
                // setWake is detached before close. The shared wake gate also
                // protects a callback retained by a faulted provider.
                driver->setWake([weak = std::weak_ptr(wake_gate_)] {
                    if (auto gate = weak.lock()) {
                        std::lock_guard lock(gate->mutex);
                        if (gate->wait)
                            gate->wait->notify();
                    }
                });
            }
            {
                std::lock_guard lock(wake_gate_->mutex);
                wake_gate_->wait = wait_.get();
            }
            {
                std::lock_guard lock(guard_);
                snapshot_.state = SessionState::Running;
                changed_.notify_all();
            }
            loop();
        } catch (const std::exception& e) {
            error = e.what();
        }
        error = shutdown(std::move(error));
        {
            std::lock_guard lock(wake_gate_->mutex);
            wake_gate_->wait = nullptr;
        }
        {
            std::lock_guard lock(guard_);
            wait_.reset();
            snapshot_.error = error;
            snapshot_.state = error.empty() ? SessionState::Closed : SessionState::Faulted;
            changed_.notify_all();
        }
    }
    struct WakeGate {
        std::mutex mutex;
        IOwnerWait* wait{};
    };
    std::shared_ptr<WakeGate> wake_gate_ = std::make_shared<WakeGate>();

  public:
    Runtime(SessionId id, SessionConfig cfg, OpenPort open, OpenWait wait)
        : config_(std::move(cfg)), open_port_(std::move(open)), open_wait_(std::move(wait)),
          tickets_{id} {
        snapshot_.id = id;
        if (config_.ports.empty() || config_.ports.size() > 32 || !config_.command_capacity ||
            config_.command_capacity > 1024 || !config_.event_capacity ||
            config_.event_capacity > 65536)
            throw std::invalid_argument("invalid session capacity");
        std::set<InterfaceId> interfaces;
        std::set<std::string> sources;
        for (auto& p : config_.ports) {
            if (p.mode == PortMode::Participant && !p.local_node)
                throw std::invalid_argument("participant requires a local node identity");
            if (p.local_node) {
                const auto& d = config_.deployment.get();
                bool declared =
                    std::any_of(d.bindings.begin(), d.bindings.end(), [&](const auto& b) {
                        if (b.interface != p.ingress.interface)
                            return false;
                        const auto& f = d.flow(b.flow);
                        return NodeIdentity::from(f.source) == *p.local_node ||
                               NodeIdentity::from(f.destination) == *p.local_node;
                    });
                if (!declared)
                    throw std::invalid_argument(
                        "local node identity absent from interface bindings");
            }
            if (p.source.empty() || !sources.insert(p.source).second ||
                !interfaces.insert(p.ingress.interface).second ||
                config_.deployment.get().ingress(p.ingress.interface) != p.ingress)
                throw std::invalid_argument("invalid session port binding");
        }
    }
    ~Runtime() {
        stop();
    }
    void start() {
        std::lock_guard life(lifecycle_);
        std::unique_lock lock(guard_);
        if (snapshot_.state != SessionState::Open)
            throw std::logic_error("session already used");
        snapshot_.state = SessionState::Starting;
        try {
            owner_ = std::thread([this] { run(); });
        } catch (...) {
            snapshot_.state = SessionState::Open;
            throw;
        }
        changed_.wait(lock, [&] {
            return snapshot_.state == SessionState::Running ||
                   snapshot_.state == SessionState::Faulted;
        });
        if (snapshot_.state == SessionState::Faulted)
            throw std::runtime_error(snapshot_.error);
    }
    void stop() {
        std::lock_guard life(lifecycle_);
        {
            std::lock_guard lock(guard_);
            if (snapshot_.state == SessionState::Open)
                snapshot_.state = SessionState::Closed;
            if (snapshot_.state == SessionState::Running) {
                snapshot_.state = SessionState::Stopping;
                wait_->notify();
            }
        }
        if (owner_.joinable())
            owner_.join();
    }
    std::future<PublicationSummary> publish(InterfaceId id, SamplePublication pub) {
        std::lock_guard lock(guard_);
        auto p = std::find_if(config_.ports.begin(), config_.ports.end(),
                              [&](auto& x) { return x.ingress.interface == id; });
        auto reject = [&](const char* reason) {
            ++snapshot_.refused;
            throw std::runtime_error(reason);
        };
        if (snapshot_.state != SessionState::Running)
            reject("session is not running");
        if (p == config_.ports.end() || p->mode != PortMode::Participant)
            reject("interface has no send permission");
        auto& flows = config_.deployment.get().flows;
        auto f =
            std::find_if(flows.begin(), flows.end(), [&](auto& f) { return f.id == pub.flow; });
        if (f == flows.end() || NodeIdentity::from(f->source) != p->local_node)
            reject("flow source outside participant identity");
        if (outstanding_ >= config_.command_capacity)
            reject("command capacity reached");
        if (pub.payload.size() > UINT16_MAX)
            reject("payload exceeds transport limit");
        auto& cmd = queue_.emplace_back(Command{id, std::move(pub), {}});
        auto result = cmd.result.get_future();
        ++outstanding_;
        ++snapshot_.queued;
        wait_->notify();
        return result;
    }
    SessionSnapshot inspect() const {
        std::lock_guard lock(guard_);
        return snapshot_;
    }
    std::vector<RuntimeEvent> take(size_t limit) {
        std::lock_guard lock(guard_);
        std::vector<RuntimeEvent> result;
        while (limit-- && !events_.empty()) {
            result.push_back(std::move(events_.front()));
            events_.pop_front();
        }
        return result;
    }
};
} // namespace
struct SessionManager::Impl {
    mutable std::mutex mutex;
    std::map<SessionId, std::shared_ptr<Runtime>> sessions;
    OpenPort port;
    OpenWait wait;
    std::shared_ptr<Runtime> get(SessionId id) const {
        std::lock_guard lock(mutex);
        return sessions.at(id);
    }
};
SessionManager::SessionManager(OpenPort port, OpenWait wait) : impl_(std::make_unique<Impl>()) {
    impl_->port = std::move(port);
    impl_->wait = std::move(wait);
}
SessionManager::~SessionManager() = default;
SessionId SessionManager::open(SessionConfig cfg) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->sessions.size() >= 64)
        throw std::runtime_error("workspace session capacity reached");
    auto id = new_session_id();
    impl_->sessions.emplace(
        id, std::make_shared<Runtime>(id, std::move(cfg), impl_->port, impl_->wait));
    return id;
}
void SessionManager::start(SessionId id) {
    impl_->get(id)->start();
}
void SessionManager::stop(SessionId id) {
    impl_->get(id)->stop();
}
void SessionManager::close(SessionId id) {
    impl_->get(id)->stop();
    std::lock_guard lock(impl_->mutex);
    impl_->sessions.erase(id);
}
SessionSnapshot SessionManager::inspect(SessionId id) const {
    return impl_->get(id)->inspect();
}
std::vector<RuntimeEvent> SessionManager::takeEvents(SessionId id, size_t n) {
    return impl_->get(id)->take(n);
}
std::future<PublicationSummary> SessionManager::publish(SessionId id, InterfaceId port,
                                                        SamplePublication cfg) {
    return impl_->get(id)->publish(port, std::move(cfg));
}
} // namespace studio
