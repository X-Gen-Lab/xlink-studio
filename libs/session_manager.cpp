#include "live_network.hpp"
#include "participant_archive.hpp"
#include "reliable_lane.hpp"
#include <condition_variable>
#include <deque>
#include <list>
#include <map>
#include <set>
#include <thread>

namespace studio {
void claim_generations(const Path&, const std::map<std::string, uint64_t>&);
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
    const std::string deployment_digest_;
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
    std::thread::id owner_id_;
    TicketSource tickets_;
    std::map<InterfaceId, Binding> ports_; // owner only
    size_t outstanding_{};
    Transactions book_;
    std::unique_ptr<ParticipantArchive> archive_;
    std::exception_ptr archive_error_;
    void archiveTransaction(const TransactionSnapshot& snapshot, bool forgotten) noexcept {
        if (archive_error_)
            return;
        try {
            auto detail = snapshot.json();
            detail.erase("feedback_frame");
            detail.erase("response");
            detail.erase("request");
            detail.erase("operation_key");
            archive_->event(forgotten ? "transaction_forgotten" : "transaction_change", steady_us(),
                            std::move(detail));
        } catch (...) {
            archive_error_ = std::current_exception();
        }
    }
    std::unique_ptr<LiveNetwork> network_;
    Json final_network_;
    std::unique_ptr<StreamWorker> storage_;
    std::map<uint32_t, StreamSlot*> streams_;
    std::map<uint64_t, TransferSnapshot> final_streams_;
    uint64_t next_transfer_{};
    OperationId next_operation_{};
    std::map<NodeIdentity, xlink_messaging_identity_t> identities_;
    std::map<uint32_t, std::unique_ptr<ReliableLane>> services_;
    std::deque<std::packaged_task<void()>> commands_;
    uint64_t event(RuntimeEvent e) {
        std::lock_guard lock(guard_);
        if (auto* h = std::get_if<FrameHandoff>(&e)) {
            snapshot_.driver_accepted += h->status == SubmitStatus::DriverAccepted;
            if (archive_ && !archive_error_)
                try {
                    archive_->event("driver_handoff", h->us,
                                    {{"ticket", h->ticket.serial},
                                     {"interface", h->interface},
                                     {"driver_accepted", h->status == SubmitStatus::DriverAccepted},
                                     {"status_code", int(h->status)}});
                } catch (...) {
                    archive_error_ = std::current_exception();
                }
        } else {
            auto& frame = std::get<Frame>(e);
            frame.id = ++snapshot_.received;
            if (archive_)
                archive_->raw(frame);
        }
        if (events_.size() >= config_.event_capacity)
            ++snapshot_.event_drops;
        else
            events_.push_back(std::move(e));
        return snapshot_.received;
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
            std::deque<std::packaged_task<void()>> commands;
            {
                std::lock_guard lock(guard_);
                if (snapshot_.state != SessionState::Running)
                    return;
                batch.swap(queue_);
                commands.swap(commands_);
            }
            for (auto& cmd : commands)
                cmd();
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
                        Frame raw = frame;
                        raw.id = event(raw);
                        if (network_)
                            network_->feed(raw);
                        for (auto& [key, lane] : services_)
                            if (config_.deployment.get().service(key).interface == id)
                                lane->feed(raw);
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
                for (auto& [key, lane] : services_) {
                    if (config_.deployment.get().service(key).interface != id)
                        continue;
                    lane->step();
                    if (auto time = lane->nextWake())
                        schedule(*time);
                    writable |= lane->waitingWritable();
                }
                if (driver.descriptor() >= 0)
                    interests.push_back({driver.descriptor(), writable});
            }
            if (network_)
                if (auto time = network_->step())
                    schedule(*time);
            if (archive_error_)
                std::rethrow_exception(archive_error_);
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
            commands_.clear();
        }
        for (auto [key, s] : streams_)
            s->cancel();
        for (auto [key, s] : streams_) {
            s->shutdown();
            if (s->snapshot().transfer)
                final_streams_[s->snapshot().transfer] = s->snapshot();
        }
        if (network_) {
            try {
                network_->close();
                final_network_ = network_->snapshot();
            } catch (const std::exception& e) {
                fault(e.what());
            }
            network_.reset();
        }
        streams_.clear();
        services_.clear();
        storage_.reset();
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
            if (!config_.capture.empty()) {
                archive_ =
                    std::make_unique<ParticipantArchive>(config_.capture, config_.deployment.get());
                book_.on_change = [this](const auto& r, bool forgotten) noexcept {
                    archiveTransaction(r, forgotten);
                };
            }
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
            if (config_.transactions) {
                auto& activation = *config_.transactions;
                if (activation.isolation_reference.empty() ||
                    activation.isolation_reference.size() > 256)
                    throw std::invalid_argument("reliable activation requires confirmed mapping "
                                                "and drained path reference");
                std::map<std::string, uint64_t> claimed;
                std::set<uint32_t> installed;
                const auto& d = config_.deployment.get();
                for (auto& cfg : config_.ports) {
                    if (cfg.mode != PortMode::Participant)
                        continue;
                    auto node = *cfg.local_node;
                    for (auto& r : d.services) {
                        if (r.interface != cfg.ingress.interface)
                            continue;
                        BusinessHandler handler;
                        if (r.kind == "STREAM") {
                            if (node != NodeIdentity::from(r.target) &&
                                node != NodeIdentity::from(r.source))
                                continue;
                            if (!storage_)
                                storage_ = std::make_unique<StreamWorker>(
                                    [weak = std::weak_ptr(wake_gate_)] {
                                        if (auto gate = weak.lock()) {
                                            std::lock_guard lock(gate->mutex);
                                            if (gate->wait)
                                                gate->wait->notify();
                                        }
                                    });
                        } else if (node == NodeIdentity::from(r.target)) {
                            auto h = activation.handlers.find(r.id);
                            if (h == activation.handlers.end())
                                continue;
                            handler = h->second;
                            installed.insert(r.id);
                        } else if (node != NodeIdentity::from(r.source))
                            continue;
                        services_.emplace(
                            r.id, std::make_unique<ReliableLane>(
                                      d, r, node, *ports_.at(r.interface).resource->port, tickets_,
                                      book_, identities_[node], std::move(handler),
                                      [this](FrameHandoff h) { event(h); }, storage_.get()));
                        if (r.kind == "STREAM")
                            streams_.emplace(r.id, &services_.at(r.id)->stream());
                        auto owner = std::to_string(node.domain) + "/" + std::to_string(node.node);
                        claimed.emplace("node/" + owner, node.generation);
                        for (auto can : {r.forward_can, r.feedback_can})
                            claimed.emplace("mapping/" + owner + "/" +
                                                std::to_string(d.link(r.interface).id) + "/" +
                                                std::to_string(can),
                                            r.mapping);
                    }
                }
                if (config_.routing) {
                    auto send = [this](const Frame& raw, MonoTime deadline) {
                        if (tickets_.serial == UINT64_MAX)
                            return SubmitStatus::Failed;
                        auto ticket = TxTicket{tickets_.generation, ++tickets_.serial};
                        auto now = steady_us();
                        auto result = ports_.at(raw.ingress.interface)
                                          .resource->port->submit(raw, ticket, now, deadline);
                        if (result.ticket != ticket)
                            return SubmitStatus::Failed;
                        event(FrameHandoff{ticket, raw.ingress.interface, raw.can, now,
                                           result.status, false, true});
                        return result.status;
                    };
                    network_ = std::make_unique<LiveNetwork>(config_, *config_.routing, send,
                                                             identities_, claimed);
                }
                if (installed.size() != activation.handlers.size() ||
                    (services_.empty() && !network_))
                    throw std::invalid_argument(
                        "no authorized reliable service for requested local role");
                claim_generations(activation.generation_store, claimed);
            }
            {
                std::lock_guard lock(wake_gate_->mutex);
                wake_gate_->wait = wait_.get();
            }
            {
                std::lock_guard lock(guard_);
                owner_id_ = std::this_thread::get_id();
                snapshot_.state = SessionState::Running;
                changed_.notify_all();
            }
            loop();
        } catch (const std::exception& e) {
            error = e.what();
        }
        error = shutdown(std::move(error));
        if (archive_) {
            book_.on_change = {};
            try {
                if (archive_error_)
                    std::rethrow_exception(archive_error_);
                for (auto& [_, row] : final_streams_)
                    archive_->event("stream_final", steady_us(), row.json());
                archive_->event("session_closed", steady_us(), {{"fault", error}});
                archive_->finish(error.empty());
            } catch (const std::exception& e) {
                if (error.empty())
                    error = e.what();
            }
            archive_.reset();
        }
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
        : config_(std::move(cfg)), deployment_digest_(content_digest(config_.deployment.get().document)),
          open_port_(std::move(open)), open_wait_(std::move(wait)), tickets_{id} {
        snapshot_.id = id;
        if (config_.routing && !config_.transactions)
            throw std::invalid_argument("router requires explicit isolation and storage");
        if (config_.ports.empty() || config_.ports.size() > 32 || !config_.command_capacity ||
            config_.command_capacity > 1024 || !config_.event_capacity ||
            config_.event_capacity > 65536)
            throw std::invalid_argument("invalid session capacity");
        if (config_.sample_flow) {
            const auto& deploy = config_.deployment.get();
            const auto& f = deploy.flow(*config_.sample_flow);
            if (config_.raw || config_.transactions || config_.ports.size() != 1 ||
                f.kind != "SAMPLE" || config_.ports[0].mode != PortMode::Participant ||
                config_.ports[0].local_node != NodeIdentity::from(f.source) ||
                std::none_of(deploy.bindings.begin(), deploy.bindings.end(), [&](const auto& b) {
                    return b.flow == f.id && b.interface == config_.ports[0].ingress.interface;
                }))
                throw std::invalid_argument("invalid SAMPLE grant");
        }
        if (config_.raw) {
            const auto& grant = *config_.raw;
            const auto& deploy = config_.deployment.get();
            auto port = std::find_if(config_.ports.begin(), config_.ports.end(), [&](auto& p) {
                return p.ingress.interface == grant.interface && p.local_node == grant.node &&
                       p.mode == PortMode::Participant;
            });
            if (port == config_.ports.end() || grant.can > 0x1fffffff)
                throw std::invalid_argument("invalid raw grant");
            for (const auto& b : deploy.bindings)
                if (b.interface == grant.interface &&
                    (b.can == grant.can ||
                     (b.mode == "compact" && ((b.can ^ grant.can) & 0x03ffffffU) == 0)) &&
                    (b.can != grant.can || b.mode != "compact" ||
                     NodeIdentity::from(deploy.flow(b.flow).source) != grant.node || grant.fd))
                    throw std::invalid_argument("raw CAN ID belongs to another protocol binding");
            for (const auto& service : deploy.services)
                if (service.interface == grant.interface &&
                    (service.forward_can == grant.can || service.feedback_can == grant.can))
                    throw std::invalid_argument("raw CAN ID belongs to a reliable service");
            if (deploy.network)
                for (auto& [_, c] : deploy.network->channels)
                    if (c.interface == grant.interface && (c.ab == grant.can || c.ba == grant.can))
                        throw std::invalid_argument("raw CAN ID belongs to a network binding");
        }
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
                for (auto& r : d.services)
                    declared |= r.interface == p.ingress.interface &&
                                (NodeIdentity::from(r.source) == *p.local_node ||
                                 NodeIdentity::from(r.target) == *p.local_node);
                if (config_.routing && d.network) {
                    auto it = d.network->stations.find({p.local_node->domain, p.local_node->node});
                    declared |= it != d.network->stations.end() &&
                                it->second.generation == p.local_node->generation &&
                                it->second.interfaces.contains(p.ingress.interface);
                }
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
        if (config_.raw || (config_.sample_flow && *config_.sample_flow != pub.flow))
            reject("SAMPLE outside session grant");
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
    // Post bounded work to the owner. No SDK object or borrowed callback span crosses threads.
    template <typename F> auto invoke(F call, bool terminal_read = false) -> decltype(call()) {
        std::unique_lock lock(guard_);
        if (terminal_read &&
            (snapshot_.state == SessionState::Closed || snapshot_.state == SessionState::Faulted))
            return call();
        if (owner_id_ == std::this_thread::get_id())
            throw std::logic_error("transaction service cannot reenter its owner");
        if (snapshot_.state != SessionState::Running ||
            commands_.size() + outstanding_ >= config_.command_capacity)
            throw std::runtime_error("session stopped or command capacity reached");
        std::packaged_task<decltype(call())()> task(std::move(call));
        auto result = task.get_future();
        commands_.emplace_back([task = std::move(task)]() mutable { task(); });
        wait_->notify();
        lock.unlock();
        return result.get();
    }
    SubmitResult raw(InterfaceId iface, Frame frame, MonoTime deadline) {
        return invoke([&, frame] {
            auto& grant = config_.raw;
            if (!grant || grant->interface != iface || grant->can != frame.can ||
                grant->fd != bool(frame.flags & FD) || frame.media.index() ||
                frame.flags != uint16_t(Extended | (grant->fd ? FD : 0)) ||
                frame.size > (grant->fd ? 64 : 8) || dlc_for_size(frame.size) != frame.dlc ||
                (frame.size > 8 && frame.size != 12 && frame.size != 16 && frame.size != 20 &&
                 frame.size != 24 && frame.size != 32 && frame.size != 48 && frame.size != 64))
                throw std::invalid_argument("frame outside participant grant");
            for (const auto& b : config_.deployment.get().bindings)
                if (b.interface == iface && b.can == frame.can && frame.size != 8)
                    throw std::invalid_argument("Compact frame requires eight bytes");
            if (tickets_.serial == UINT64_MAX)
                throw std::overflow_error("TX ticket exhausted");
            TxTicket t{tickets_.generation, ++tickets_.serial};
            auto now = steady_us();
            if (deadline <= now)
                return SubmitResult{t, SubmitStatus::Expired};
            auto result = ports_.at(iface).resource->port->submit(frame, t, now, deadline);
            if (result.ticket != t)
                throw std::runtime_error("driver ticket mismatch");
            event(FrameHandoff{t, iface, frame.can, now, result.status, false, false});
            return result;
        });
    }
    Json networkSnapshot() {
        return invoke(
            [&] {
                if (network_)
                    return network_->snapshot();
                if (!final_network_.is_null())
                    return final_network_;
                throw std::invalid_argument("local router inactive");
            },
            true);
    }
    Json publishGroup(uint16_t id, const Bytes& bytes) {
        return invoke([&] {
            if (!network_)
                throw std::invalid_argument("local router inactive");
            return network_->publishGroup(id, bytes);
        });
    }
    Json submitRouted(uint16_t id, const Bytes& bytes) {
        return invoke([&] {
            if (!network_)
                throw std::invalid_argument("local router inactive");
            return network_->submit(id, bytes);
        });
    }
    OperationId submit(uint32_t service, Bytes data, MonoTime deadline, std::string key) {
        if (data.size() > 4096 || key.size() > 128)
            throw std::invalid_argument("transaction exceeds capacity");
        return invoke([&, this] {
            if (book_.rows.size() >= 256 || next_operation_ == UINT64_MAX)
                throw std::runtime_error("collect and forget settled operations");
            auto id = ++next_operation_;
            services_.at(service)->submit(id, std::move(data), deadline, std::move(key));
            return id;
        });
    }
    StreamSlot& slot(uint64_t id) {
        if (id)
            for (auto [_, s] : streams_)
                if (s->snapshot().transfer == id)
                    return *s;
        throw std::invalid_argument("unknown transfer in session");
    }
    uint64_t startTransfer(uint32_t service, TransferRequest req, bool automatic, Json proof) {
        return invoke([&] {
            auto& lane = services_.at(service)->stream();
            const auto& d = config_.deployment.get();
            auto link = d.link(d.service(service).interface).id;
            for (auto [key, s] : streams_)
                if (s->busy() && d.link(d.service(key).interface).id == link)
                    throw std::runtime_error("bulk transfer reservation on link is occupied");
            if (final_streams_.size() + streams_.size() >= 256)
                throw std::runtime_error("forget archived transfers to free history capacity");
            auto previous = lane.snapshot();
            if (next_transfer_ == UINT64_MAX)
                throw std::runtime_error("transfer identifiers exhausted");
            auto id = ++next_transfer_;
            lane.start(tickets_.generation, id, std::move(req), proof, automatic);
            if (previous.transfer)
                final_streams_.emplace(previous.transfer, std::move(previous));
            return id;
        });
    }
    TransferSnapshot transfer(uint64_t id) {
        return invoke(
            [&] {
                if (auto it = final_streams_.find(id); it != final_streams_.end())
                    return it->second;
                return slot(id).snapshot();
            },
            true);
    }
    std::vector<TransferSnapshot> transfers() {
        return invoke(
            [&] {
                auto rows = final_streams_;
                for (auto [_, s] : streams_)
                    if (s->snapshot().transfer)
                        rows.emplace(s->snapshot().transfer, s->snapshot());
                std::vector<TransferSnapshot> out;
                for (auto& [_, r] : rows)
                    out.push_back(std::move(r));
                return out;
            },
            true);
    }
    void forgetTransfer(uint64_t id) {
        invoke(
            [&] {
                if (!final_streams_.erase(id))
                    throw std::runtime_error("only archived transfers may be forgotten");
            },
            true);
    }
    void pauseTransfer(uint64_t id, bool pause) {
        invoke([&] { slot(id).pause(pause); });
    }
    void cancelTransfer(uint64_t id) {
        invoke([&] { slot(id).cancel(); });
    }
    void grantTransfer(uint64_t id, uint32_t credit) {
        invoke([&] { slot(id).grant(credit); });
    }
    TransactionChanges changes(uint64_t after) {
        return invoke([&] { return book_.since(after); }, true);
    }
    TransactionSnapshot transaction(OperationId id) {
        return invoke([&] { return book_.rows.at(id); }, true);
    }
    std::vector<TransactionSnapshot> transactions() {
        return invoke(
            [this] {
                std::vector<TransactionSnapshot> rows;
                rows.reserve(book_.rows.size());
                for (auto& [id, row] : book_.rows)
                    rows.push_back(row);
                return rows;
            },
            true);
    }
    void cancel(OperationId id) {
        invoke([&] {
            const auto& row = book_.rows.at(id);
            if (!row.terminal())
                services_.at(row.service)->cancel(row);
        });
    }
    void forget(OperationId id) {
        invoke(
            [&] {
                if (!book_.rows.at(id).terminal())
                    throw std::runtime_error("operation is active");
                book_.record(book_.rows.at(id), true);
                book_.rows.erase(id);
            },
            true);
    }
    std::vector<OperationView> operations() {
        return invoke([this] {
            std::vector<OperationView> rows;
            for (const auto& [id, row] : book_.rows)
                rows.push_back({row, deployment_digest_});
            auto transfers = final_streams_;
            for (const auto& [id, slot] : streams_)
                if (slot->snapshot().transfer)
                    transfers.insert_or_assign(slot->snapshot().transfer, slot->snapshot());
            for (const auto& [id, row] : transfers)
                rows.push_back({row, deployment_digest_});
            return rows;
        }, true);
    }
    std::vector<CapabilityStatus> capabilities() {
        return invoke([this] {
            using Kind = CapabilityKind;
            using State = CapabilityAvailability;
            using Origin = CapabilityEvidence;
            const auto& d = config_.deployment.get();
            std::vector<CapabilityStatus> rows;
            for (const auto& port : config_.ports) {
                const auto iface = port.ingress.interface;
                rows.push_back({Kind::Observe, State::Authorized, Origin::LocalRuntime,
                                "Session input is open.", iface});
                if (port.mode != PortMode::Participant)
                    continue;
                if (config_.raw && config_.raw->interface == iface)
                    rows.push_back({Kind::RawTransmit, State::Authorized, Origin::LocalRuntime,
                                    "Scoped raw grant.", iface, config_.raw->can});
                for (const auto& binding : d.bindings) {
                    const auto& flow = d.flow(binding.flow);
                    if (binding.interface == iface && flow.kind == "SAMPLE" && !config_.raw &&
                        (!config_.sample_flow || *config_.sample_flow == flow.id) &&
                        port.local_node == NodeIdentity::from(flow.source))
                        rows.push_back({Kind::SamplePublish, State::Authorized, Origin::LocalRuntime,
                                        "Declared outbound SAMPLE and matching local identity.", iface, flow.id});
                }
            }
            for (const auto& service : d.services) {
                auto kind = service.kind == "RPC" ? Kind::RpcCall :
                            service.kind == "EVENT" ? Kind::EventSubmit : Kind::StreamTransfer;
                auto lane = services_.find(service.id);
                bool active = lane != services_.end() &&
                              (kind == Kind::StreamTransfer ? lane->second->canTransfer() : lane->second->canSubmit());
                rows.push_back({kind, active ? State::Authorized : State::Unavailable,
                                active ? Origin::LocalRuntime : Origin::Deployment,
                                active ? "Scoped service on an open Participant." :
                                         "No active outgoing service with the required identity.",
                                service.interface, service.id});
            }
            if (network_) {
                rows.push_back({Kind::RoutedOperation, State::Configurable, Origin::LocalRuntime,
                                "Select a route owned by the local station."});
                rows.push_back({Kind::GroupPublish, State::Configurable, Origin::LocalRuntime,
                                "Select a locally published group from the active plan."});
            }
            rows.push_back({Kind::ClockQuery, State::Unavailable, Origin::Deployment,
                            "No trusted clock service is configured."});
            rows.push_back({Kind::SecurityQuery, State::Unavailable, Origin::Deployment,
                            "No security association service is configured."});
            return rows;
        });
    }
    Json serviceStats() {
        return invoke([this] {
            auto j = Json::array();
            for (auto& [id, s] : services_)
                if (!streams_.contains(id))
                    j.push_back(s->stats());
            return j;
        });
    }
    void retire(NodeIdentity old, uint64_t gen) {
        invoke([&] {
            bool found = false;
            if (gen <= old.generation)
                throw std::invalid_argument("expected newer verified peer");
            for (auto& [id, s] : services_) {
                auto& r = config_.deployment.get().service(id);
                auto stat = s->stats();
                auto peer = NodeIdentity::from(stat.at("incoming") == true ? r.source : r.target);
                if (peer == old && !stat.at("retired").get<bool>() &&
                    stat.at("peer_generation") == old.generation) {
                    s->retire(gen);
                    found = true;
                }
            }
            if (!found)
                throw std::invalid_argument("unknown active peer generation");
        });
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
SubmitResult SessionManager::submitRaw(SessionId id, InterfaceId iface, Frame frame,
                                       MonoTime deadline) {
    return impl_->get(id)->raw(iface, std::move(frame), deadline);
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
OperationId SessionManager::submitTransaction(SessionId s, uint32_t service, Bytes b, MonoTime d,
                                              std::string key) {
    return impl_->get(s)->submit(service, std::move(b), d, std::move(key));
}
TransactionChanges SessionManager::transactionChanges(SessionId s, uint64_t after) {
    return impl_->get(s)->changes(after);
}
TransactionSnapshot SessionManager::transaction(SessionId s, OperationId id) {
    return impl_->get(s)->transaction(id);
}
std::vector<TransactionSnapshot> SessionManager::transactions(SessionId s) {
    return impl_->get(s)->transactions();
}
void SessionManager::cancelTransaction(SessionId s, OperationId id) {
    impl_->get(s)->cancel(id);
}
void SessionManager::forgetTransaction(SessionId s, OperationId id) {
    impl_->get(s)->forget(id);
}
std::vector<OperationView> SessionManager::operations(SessionId s) {
    return impl_->get(s)->operations();
}
std::vector<CapabilityStatus> SessionManager::capabilities(SessionId s) {
    return impl_->get(s)->capabilities();
}
Json SessionManager::networkSnapshot(SessionId s) {
    return impl_->get(s)->networkSnapshot();
}
Json SessionManager::publishGroup(SessionId s, uint16_t id, const Bytes& bytes) {
    return impl_->get(s)->publishGroup(id, bytes);
}
Json SessionManager::submitRouted(SessionId s, uint16_t id, const Bytes& bytes) {
    return impl_->get(s)->submitRouted(id, bytes);
}
Json SessionManager::transactionServices(SessionId s) {
    return impl_->get(s)->serviceStats();
}
uint64_t SessionManager::startTransfer(SessionId s, uint32_t k, TransferRequest r, bool automatic) {
    auto proof = r.recovery ? r.recovery() : Json(nullptr);
    if (r.recovery) {
        if (proof.is_null())
            throw std::runtime_error("checkpoint unavailable");
        r.recovery = [proof] { return proof; };
    }
    return impl_->get(s)->startTransfer(k, std::move(r), automatic, std::move(proof));
}
TransferSnapshot SessionManager::transfer(SessionId s, uint64_t id) {
    return impl_->get(s)->transfer(id);
}
std::vector<TransferSnapshot> SessionManager::transfers(SessionId s) {
    return impl_->get(s)->transfers();
}
void SessionManager::forgetTransfer(SessionId s, uint64_t id) {
    impl_->get(s)->forgetTransfer(id);
}
void SessionManager::cancelTransfer(SessionId s, uint64_t id) {
    impl_->get(s)->cancelTransfer(id);
}
void SessionManager::pauseTransfer(SessionId s, uint64_t id, bool pause) {
    impl_->get(s)->pauseTransfer(id, pause);
}
void SessionManager::grantTransfer(SessionId s, uint64_t id, uint32_t limit) {
    impl_->get(s)->grantTransfer(id, limit);
}
void SessionManager::retirePeer(SessionId s, NodeIdentity old, uint64_t gen) {
    impl_->get(s)->retire(old, gen);
}
} // namespace studio
