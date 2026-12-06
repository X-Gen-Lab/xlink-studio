#include "studio/runtime/session.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <map>
#include <set>
#include <thread>
#ifdef TEST_BLOCKED_GUI
#include <QApplication>
#include <QTimer>
#endif
using namespace studio;
using namespace std::chrono_literals;
namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
template <typename Action> void refused(Action action) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("expected refusal");
}
void eventually(auto predicate) {
    auto end = std::chrono::steady_clock::now() + 3s;
    while (!predicate()) {
        require(std::chrono::steady_clock::now() < end, "runtime did not progress independently");
        std::this_thread::sleep_for(2ms);
    }
}
SamplePublication sample(uint32_t flow, uint32_t seq, uint32_t count = 1) {
    SamplePublication p;
    p.flow = flow;
    p.sequence = seq;
    p.count = count;
    p.payload = {0x85, 0xff, 0x2d, 0};
    p.period_us = 5000;
    p.residence_us = 100000;
    p.lifetime_us = 500000;
    return p;
}
void exchange(const Deployment& d) {
    std::map<std::string, std::unique_ptr<ITransportPort>> ports;
    std::vector<PortConfig> left, right;
    for (auto iface : {10, 20}) {
        auto in = d.ingress(iface);
        left.push_back({"left" + std::to_string(iface), in, PortMode::Participant,
                        NodeIdentity::from(d.flow(iface == 10 ? 70001 : 70002).source)});
        right.push_back(
            {"right" + std::to_string(iface), in,
             iface == 20 ? PortMode::Observer : PortMode::Participant,
             iface == 20 ? std::nullopt : std::optional(NodeIdentity::from(d.flow(70003).source))});
        auto pair = make_virtual_can_pair(left.back(), right.back(), 4);
        ports[left.back().source] = std::move(pair.first);
        ports[right.back().source] = std::move(pair.second);
    }
    SessionManager manager([&](auto& cfg) { return std::move(ports.at(cfg.source)); },
                           make_provider_wait);
    auto sender = manager.open({DeploymentSnapshot(d), left, 2, 1024});
    auto peer = manager.open({DeploymentSnapshot(d), right, 4, 1024});
    manager.start(peer);
    manager.start(sender);
    refused([&] { manager.publish(peer, 20, sample(70002, 1)); });
    refused([&] { manager.publish(sender, 10, sample(70003, 1)); });
    auto a = manager.publish(sender, 10, sample(70001, 1, 3));
    auto b = manager.publish(sender, 20, sample(70002, 1, 3));
    auto reverse = manager.publish(peer, 10, sample(70003, 1, 1));
    for (auto* f : {&a, &b, &reverse}) {
        require(f->wait_for(4s) == std::future_status::ready, "publication timeout");
        require(!f->get().error, "publication failed");
    }
    auto second = manager.publish(sender, 10, sample(70001, 4));
    require(!second.get().error, "second command on same lane failed");
    eventually([&] {
        return manager.inspect(peer).received == 91 && manager.inspect(sender).received == 13;
    });
    Engine rx(d);
    std::vector<uint32_t> sequences[2];
    for (auto& e : manager.takeEvents(peer, 1024)) {
        if (auto* f = std::get_if<Frame>(&e)) {
            auto decoded = rx.ingest(*f);
            if (decoded.state == "decoded") {
                require(decoded.detail["fields"][0]["raw"] == -123, "payload changed");
                unsigned slot = f->ingress.interface == 10 ? 0 : 1;
                require(decoded.detail["flow"] == 70001 + slot, "incorrect interface binding");
                sequences[slot].push_back(decoded.detail["sequence"]);
            }
        }
    }
    require(sequences[0] == std::vector<uint32_t>({1, 2, 3, 4}) &&
                sequences[1] == std::vector<uint32_t>({1, 2, 3}),
            "duplicate or missing transfer after lane reuse");
    Engine left_observer(d);
    uint64_t last{};
    unsigned reverse_count{};
    for (auto& e : manager.takeEvents(sender, 1024)) {
        if (auto* h = std::get_if<FrameHandoff>(&e)) {
            require(h->ticket.session_generation == sender && h->ticket.serial > last,
                    "ticket reused");
            last = h->ticket.serial;
        } else if (left_observer.ingest(std::get<Frame>(e)).state == "decoded")
            ++reverse_count;
    }
    require(reverse_count == 1, "reverse SDK record was not decoded");
    auto long_job = manager.publish(sender, 10, sample(70001, 5, UINT32_MAX));
    eventually([&] { return manager.inspect(peer).received >= 104; });
    manager.stop(sender);
    auto cancelled = long_job.get();
    require(cancelled.error == "session_stopped" && cancelled.driver_accepted >= 13,
            "stop lost local evidence");
    require(manager.inspect(sender).state == SessionState::Closed, "close not confirmed");
    refused([&] { manager.publish(sender, 10, sample(70001, 1)); });
    refused([&] { manager.start(sender); });
    manager.close(sender);
    refused([&] { manager.inspect(sender); });
    require(manager.inspect(peer).state == SessionState::Running, "other session stopped");
    manager.close(peer);
}
void event_capacity(const Deployment& d) {
    auto in = d.ingress(10);
    PortConfig tx{"producer", in, PortMode::Participant, NodeIdentity::from(d.flow(70001).source)};
    PortConfig rx{"limited-observer", in, PortMode::Observer};
    auto pair = make_virtual_can_pair(tx, rx, 64);
    SessionManager manager(
        [&](auto& p) {
            return p.source == tx.source ? std::move(pair.first) : std::move(pair.second);
        },
        make_provider_wait);
    auto left = manager.open({DeploymentSnapshot(d), {tx}, 1, 1});
    auto right = manager.open({DeploymentSnapshot(d), {rx}, 1, 1});
    manager.start(right);
    manager.start(left);
    auto first = sample(70001, 1);
#ifdef TEST_BLOCKED_GUI
    first.period_us = 400000;
#endif
    auto done = manager.publish(left, 10, first).get();
    eventually([&] { return manager.inspect(right).received == 13; });
    require(done.driver_accepted == 13 && manager.inspect(left).event_drops == 12 &&
                manager.inspect(right).event_drops == 12 &&
                manager.takeEvents(right, 10).size() == 1,
            "slow consumer blocked protocol or hid event loss");
#ifdef TEST_BLOCKED_GUI
    auto batch = sample(70001, 2, 8);
    batch.period_us = 400000;
    auto pending = manager.publish(left, 10, batch);
    std::this_thread::sleep_for(5s);
    require(pending.wait_for(0s) == std::future_status::ready, "owner stalled during 5s GUI block");
    auto progress = pending.get();
    require(!progress.error && progress.locally_released == 8 &&
                manager.inspect(right).received == 117,
            "blocked GUI changed transport completion");
#endif
}
struct Probe {
    bool destroy{}, close{}, stop{}, owner_consistent{true};
    std::thread::id owner;
    std::atomic_size_t polls{};
};
class FaultPort final : public ITransportPort {
    std::shared_ptr<Probe> p_;
    void check() {
        p_->owner_consistent &= p_->owner == std::this_thread::get_id();
    }

  public:
    explicit FaultPort(std::shared_ptr<Probe> p) : p_(std::move(p)) {
        p_->owner = std::this_thread::get_id();
    }
    ~FaultPort() override {
        p_->destroy = true;
    }
    PortCapabilities capabilities() const override {
        return {};
    }
    SubmitResult submit(const Frame&, TxTicket t, MonoTime, MonoTime) override {
        check();
        return {t, SubmitStatus::Busy};
    }
    bool writable() const override {
        return false;
    }
    void poll(const EmitFrame&, MonoTime, size_t) override {
        check();
        ++p_->polls;
    }
    void stopIngress() override {
        check();
        p_->stop = true;
    }
    DrainStatus drain() override {
        check();
        return DrainStatus::Faulted;
    }
    void close() override {
        check();
        p_->close = true;
    }
};
void failure(const Deployment& d) {
    auto probe = std::make_shared<Probe>();
    SessionManager manager([&](const auto&) { return std::make_unique<FaultPort>(probe); },
                           make_provider_wait);
    SessionConfig cfg{DeploymentSnapshot(d),
                      {{"fault-probe", d.ingress(10), PortMode::Participant,
                        NodeIdentity::from(d.flow(70001).source)}},
                      1,
                      1};
    auto id = manager.open(cfg);
    manager.start(id);
    eventually([&] { return probe->polls > 0; });
    auto polls = probe->polls.load();
    std::this_thread::sleep_for(30ms);
    require(probe->polls == polls, "idle owner repeatedly polled without a wake");
    auto job = manager.publish(id, 10, sample(70001, 1));
    refused([&] { manager.publish(id, 10, sample(70001, 2)); });
    eventually([&] { return !manager.takeEvents(id, 1).empty(); });
    manager.stop(id);
    require(job.get().error == "session_stopped", "blocked job was not settled");
    auto info = manager.inspect(id);
    require(info.state == SessionState::Faulted && info.refused == 1 &&
                info.error == "driver_drain_unconfirmed",
            "drain evidence lost");
    require(probe->stop && !probe->close && !probe->destroy && probe->owner_consistent &&
                probe->owner != std::this_thread::get_id(),
            "uncertain resource was freed or accessed off-owner");
    manager.close(id);
    auto fresh = manager.open(cfg);
    require(fresh != id, "session generation reused");
    refused([&] { manager.start(fresh); });
}
void run(const char* path) {
    auto doc = Deployment::load(path).document;
    Json f = doc.at("flows")[0], b = doc.at("bindings")[0];
    f["id"] = b["flow"] = 70003;
    std::swap(f["source"], f["destination"]);
    b["can_id"] = 134218020;
    doc["flows"].push_back(f);
    doc["bindings"].push_back(b);
    auto d = Deployment::parse(doc);
    exchange(d);
    event_capacity(d);
    failure(d);
}
} // namespace
int main(int argc, char** argv) try {
    if (argc != 2)
        return 2;
#ifdef TEST_BLOCKED_GUI
    QApplication app(argc, argv);
    int result = 1;
    QTimer::singleShot(0, &app, [&] {
        bool ui_advanced{};
        QTimer probe;
        QObject::connect(&probe, &QTimer::timeout, &app, [&] { ui_advanced = true; });
        probe.start(1);
        try {
            run(argv[1]);
            require(!ui_advanced, "UI thread pumped while intentionally blocked");
            result = 0;
        } catch (const std::exception& e) {
            std::cerr << e.what() << '\n';
        }
        app.quit();
    });
    app.exec();
    return result;
#else
    run(argv[1]);
    return 0;
#endif
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
