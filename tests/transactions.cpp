#include "studio/runtime/session.hpp"
#include <atomic>
#include <iostream>
#include <mutex>
#include <thread>
#include <xlink/bindings/can/frame.h>
#include <xlink/codec/canonical.h>
using namespace studio;
using namespace std::chrono_literals;
namespace {
void check(bool passed, const char* message) {
    if (!passed)
        throw std::runtime_error(message);
}
void until(auto condition) {
    auto end = std::chrono::steady_clock::now() + 5s;
    while (!condition()) {
        check(std::chrono::steady_clock::now() < end, "owner did not progress");
        std::this_thread::sleep_for(2ms);
    }
}
void refused(auto action) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("expected admission refusal");
}
// Faults apply to the virtual wire, after the real SDK's segmentation.
struct Wire {
    std::atomic<bool> drop_first{}, muted{}, busy_once{};
    std::atomic<unsigned> busy{}, dropped{};
    std::mutex lock;
    std::vector<Frame> injected;
    std::vector<Frame> observed;
};
class TestPort final : public ITransportPort {
    std::unique_ptr<ITransportPort> port_;
    Wire& wire_;

  public:
    TestPort(std::unique_ptr<ITransportPort> port, Wire& wire)
        : port_(std::move(port)), wire_(wire) {}
    PortCapabilities capabilities() const override {
        return port_->capabilities();
    }
    SubmitResult submit(const Frame& f, TxTicket ticket, MonoTime now, MonoTime deadline) override {
        if (wire_.busy_once.exchange(false)) {
            ++wire_.busy;
            return {ticket, SubmitStatus::Busy};
        }
        if (wire_.muted || wire_.drop_first.exchange(false)) {
            ++wire_.dropped;
            return {ticket, SubmitStatus::DriverAccepted};
        }
        auto result = port_->submit(f, ticket, now, deadline);
        if (result.status == SubmitStatus::DriverAccepted) {
            std::lock_guard lock(wire_.lock);
            wire_.observed.push_back(f);
        }
        return result;
    }
    void poll(const EmitFrame& emit, MonoTime now, size_t budget) override {
        std::vector<Frame> frames;
        {
            std::lock_guard lock(wire_.lock);
            frames.swap(wire_.injected);
        }
        for (auto& f : frames) {
            f.us = now;
            emit(f);
        }
        port_->poll(
            [&](const Frame& received) {
                auto local = received;
                local.flags |= LocalEcho;
                return emit(local);
            },
            now, budget);
    }
    void setWake(std::function<void()> wake) override {
        port_->setWake(std::move(wake));
    }
    bool writable() const override {
        return port_->writable();
    }
    void stopIngress() override {
        port_->stopIngress();
    }
    DrainStatus drain() override {
        return port_->drain();
    }
    void close() override {
        port_->close();
    }
};
struct Pair {
    const Deployment& d;
    Wire client_wire, server_wire;
    std::atomic<unsigned> executions{}, delivered{};
    std::atomic<bool> blocked{};
    PortConfig left, right;
    VirtualPortPair pair;
    SessionManager manager;
    SessionId client, server;
    Pair(const Deployment& project, const Path& store)
        : d(project), left{"test-client", d.ingress(10), PortMode::Participant,
                           NodeIdentity::from(d.service(100).source)},
          right{"test-server", d.ingress(10), PortMode::Participant,
                NodeIdentity::from(d.service(100).target)},
          pair(make_virtual_can_pair(left, right, 256)),
          manager(
              [&](const PortConfig& p) -> std::unique_ptr<ITransportPort> {
                  if (p.source == left.source)
                      return std::make_unique<TestPort>(std::move(pair.first), client_wire);
                  return std::make_unique<TestPort>(std::move(pair.second), server_wire);
              },
              make_provider_wait) {
        TransactionActivation active{store, "fresh virtual pair"};
        client = manager.open({DeploymentSnapshot(d), {left}, 32, 1024, active});
        for (auto& s : d.services) {
            if (s.kind == "RPC")
                active.handlers[s.id] =
                    [this](std::span<const uint8_t> b) -> std::optional<BusinessReply> {
                    if (blocked)
                        return {};
                    ++executions;
                    if (b.front() == 99)
                        return BusinessReply{42, {}};
                    return BusinessReply{0, Bytes(b.begin(), b.end())};
                };
            else
                active.handlers[s.id] =
                    [this](std::span<const uint8_t>) -> std::optional<BusinessReply> {
                    if (blocked)
                        return {};
                    ++delivered;
                    return BusinessReply{};
                };
        }
        server = manager.open({DeploymentSnapshot(d), {right}, 32, 1024, active});
        manager.start(server);
        manager.start(client);
    }
    void ready() {
        until([&] {
            return manager.transactionServices(client).at(0).at("active") == true &&
                   manager.transactionServices(server).at(0).at("active") == true;
        });
    }
    OperationId submit(unsigned service = 100, Bytes data = {1, 2, 3, 4},
                       uint32_t timeout = 2000000) {
        return manager.submitTransaction(client, service, std::move(data),
                                         transaction_now() + timeout, "product-key");
    }
    TransactionSnapshot inspect(OperationId id) {
        return manager.transaction(client, id);
    }
    TransactionSnapshot wait(OperationId id) {
        until([&] { return inspect(id).terminal(); });
        return inspect(id);
    }
};
void capacity_and_conflict(const Deployment& source, const Path& tmp) {
    auto doc = source.document;
    auto& profile = doc["services"][0];
    profile["slots"] = 1;
    profile["result_hold_us"] = 1800000;
    auto d = Deployment::parse(doc);
    Pair p(d, tmp / "budget.sqlite");
    p.ready();
    auto saved = p.wait(p.submit());
    check(saved.remote == RemoteOutcome::ReportedSuccess, "first response");
    // Regenerate a structurally valid request through the SDK using the original
    // transaction identity but different business bytes.
    xlink_canonical_record_t record{};
    auto& r = d.service(100);
    Bytes changed{9, 9, 9, 9};
    record.kind = XLINK_CANONICAL_REQUEST;
    record.domain = r.source.domain;
    record.source = r.source.node;
    record.destination = r.target.node;
    record.source_endpoint = r.source.endpoint;
    record.destination_endpoint = r.target.endpoint;
    record.source_generation = r.source.generation;
    record.target_generation = r.target.generation;
    record.traffic_class = 2;
    record.identity.rpc = {saved.message, r.source.generation, *saved.transaction};
    record.payload = changed.data();
    record.payload_size = uint16_t(changed.size());
    std::array<uint8_t, 256> bytes{};
    size_t count{};
    check(xlink_canonical_encode(&record, bytes.data(), bytes.size(), &count) == XLINK_OK,
          "build conflict fixture");
    uint8_t transfer;
    {
        std::lock_guard lock(p.client_wire.lock);
        transfer = uint8_t(p.client_wire.observed.back().data[1] + 1);
    }
    {
        std::lock_guard lock(p.server_wire.lock);
        for (uint16_t offset = 0, next = 0; offset < count; offset = next) {
            Frame f;
            f.ingress = d.ingress(10);
            f.can = r.forward_can;
            check(xlink_transport_segment_encode(8, transfer, bytes.data(), uint16_t(count), offset,
                                                 f.data.data(), 8, &f.size, &next) == XLINK_OK,
                  "segment conflict fixture");
            f.dlc = f.size;
            p.server_wire.injected.push_back(f);
        }
    }
    until([&] {
        return p.manager.transactionServices(p.server)[0]["delivery_denied"].get<unsigned>() > 0;
    });
    check(p.executions == 1 && p.inspect(saved.operation).response == saved.request,
          "conflict replaced prior result");
    auto busy = p.submit(100, {2, 2, 2, 2}, 950000);
    refused([&] { p.submit(); });
    until([&] {
        return p.manager.transactionServices(p.server)[0]["ingress_busy"].get<unsigned>() > 0;
    });
    check(p.wait(busy).state == TransactionState::Timeout && p.executions == 1,
          "history capacity overwrote live record");
}
void parallel_domains(const Deployment& d, const Path& tmp) {
    auto doc = d.document;
    for (auto& r : doc["services"]) {
        r["source"][0] = 2;
        r["target"][0] = 2;
    }
    auto other = Deployment::parse(doc);
    Pair first(d, tmp / "parallel.sqlite"), second(other, tmp / "parallel.sqlite");
    first.ready();
    second.ready();
    auto a = first.submit(100, {1, 0, 0, 0}), b = second.submit(100, {2, 0, 0, 0});
    auto x = first.wait(a), y = second.wait(b);
    check(x.session != y.session && x.transaction == y.transaction &&
              x.source.domain != y.source.domain && x.response == Bytes{1, 0, 0, 0} &&
              y.response == Bytes{2, 0, 0, 0},
          "concurrent identities crossed domains");
}

void exercise(Deployment d, const Path& tmp) {
    auto base = d.document;
    auto event = base["services"][1];
    event["id"] = 102;
    event["name"] = "ReceiveOnly";
    event["ack"] = "received";
    event["source"][2] = 68;
    event["target"][2] = 69;
    event["forward_can"] = 134218244;
    event["feedback_can"] = 134218245;
    base["services"].push_back(event);
    d = Deployment::parse(base);
    auto store = tmp / "epochs.sqlite";
    std::vector<Frame> feedback;
    {
        Pair p(d, store);
        auto early = p.submit(100, {1, 2, 3, 4}, 30000);
        auto expired = p.wait(early);
        check(expired.state == TransactionState::Timeout && expired.attempts.empty(),
              "deadline before bind");
        p.ready();
        p.server_wire.drop_first = true;
        p.client_wire.busy_once = true;
        auto rpc = p.wait(p.submit());
        check(rpc.remote == RemoteOutcome::ReportedSuccess && rpc.response == rpc.request &&
                  rpc.transaction && rpc.feedback_frame && rpc.feedback_record &&
                  rpc.attempts.size() >= 2 && p.executions == 1 && p.client_wire.busy == 1 &&
                  p.server_wire.dropped == 1,
              "lost first reply must replay cached result");
        for (auto& e : p.manager.takeEvents(p.client, 1024))
            if (auto* f = std::get_if<Frame>(&e); f && f->can == d.service(100).feedback_can)
                feedback.push_back(*f);
        // Keep the complete successful reply from the second attempt.
        auto begin = std::find_if(feedback.rbegin(), feedback.rend(),
                                  [](const Frame& f) { return f.data[0] & XLINK_TRANSPORT_FIRST; });
        check(begin != feedback.rend() && feedback.back().id == *rpc.feedback_record,
              "missing raw response");
        feedback.erase(feedback.begin(), std::prev(begin.base()));
        p.client_wire.drop_first = true;
        auto lost_request = p.wait(p.submit());
        check(lost_request.remote == RemoteOutcome::ReportedSuccess &&
                  lost_request.attempts.size() >= 2 && p.executions == 2,
              "bounded retry after first request loss");
        auto failure = p.wait(p.submit(100, {99, 0, 0, 0}));
        check(failure.remote == RemoteOutcome::ReportedFailure && failure.code == 42,
              "business failure mapping");
        auto delivered = p.wait(p.submit(101));
        check(delivered.completion == "peer_delivered" &&
                  delivered.remote == RemoteOutcome::Unknown && !delivered.transaction &&
                  delivered.message != rpc.message && p.delivered == 1,
              "delivered EVENT evidence");
        p.blocked = true;
        auto received = p.wait(p.submit(102));
        check(received.completion == "peer_received" && p.delivered == 1,
              "RECEIVED precedes adoption");
        p.blocked = false;
        until([&] { return p.delivered == 2; });
        p.server_wire.muted = true;
        auto cancel = p.submit();
        until([&] { return p.executions == 4; });
        p.manager.cancelTransaction(p.client, cancel);
        auto cancelled = p.inspect(cancel);
        check(cancelled.state == TransactionState::Cancelled &&
                  cancelled.remote == RemoteOutcome::Unknown,
              "cancel undo implied");
        auto timeout = p.wait(p.submit(100, {1, 2, 3, 4}, 500000));
        check(timeout.state == TransactionState::Timeout &&
                  timeout.remote == RemoteOutcome::Unknown &&
                  timeout.attempts.size() <= d.service(100).attempts && p.executions == 5,
              "timeout issued another logical write");
        auto pending = p.submit();
        p.manager.retirePeer(p.client, *p.right.local_node, p.right.local_node->generation + 1);
        check(p.inspect(pending).status == "peer_generation_changed",
              "retire did not fence outstanding RPC");
        refused([&] { p.submit(); });
        p.manager.stop(p.client);
        check(p.inspect(rpc.operation).response == rpc.response, "closed results lost");
        p.manager.forgetTransaction(p.client, rpc.operation);
        refused([&] { p.inspect(rpc.operation); });
    }
    refused([&] { Pair reused(d, store); });
    for (auto& s : base["services"]) {
        s["source"][3] = 8;
        s["target"][3] = 10;
    }
    refused([&] { Pair reused_mapping(Deployment::parse(base), store); });
    for (auto& s : base["services"])
        s["mapping_generation"] = 12;
    auto newer = Deployment::parse(base);
    Pair fresh(newer, store);
    fresh.ready();
    fresh.server_wire.muted = true;
    // Previous run used its first identity before binding. Consume the same identity
    // so that the fresh live RPC and the stale reply share their transaction number.
    auto discarded = fresh.submit();
    fresh.manager.cancelTransaction(fresh.client, discarded);
    auto live = fresh.submit(100, {7, 7, 7, 7}, 650000);
    until([&] { return !fresh.inspect(live).attempts.empty(); });
    {
        std::lock_guard lock(fresh.client_wire.lock);
        fresh.client_wire.injected = feedback;
    }
    until([&] {
        return fresh.manager.transactionServices(fresh.client)[0]["rejected"].get<unsigned>() > 0;
    });
    auto stale = fresh.wait(live);
    check(stale.state == TransactionState::Timeout && !stale.feedback_record &&
              stale.remote == RemoteOutcome::Unknown,
          "old peer response settled a new operation");
}
} // namespace
int main(int argc, char** argv) {
    auto tmp =
        std::filesystem::temp_directory_path() /
        ("xlink-s3-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        check(argc == 2, "pass reliable deployment");
        auto d = Deployment::load(argv[1]);
        exercise(d, tmp);
        capacity_and_conflict(d, tmp);
        parallel_domains(d, tmp);
        std::filesystem::remove_all(tmp);
        return 0;
    } catch (const std::exception& e) {
        std::filesystem::remove_all(tmp);
        std::cerr << e.what() << "\n";
        return 1;
    }
}
