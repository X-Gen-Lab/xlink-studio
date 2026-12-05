#include "studio/runtime/network.hpp"
#include "studio/providers.hpp"
#include "studio/runtime/session.hpp"
#include <algorithm>
#include <atomic>
#include <iostream>
#include <mutex>
#include <thread>
using namespace studio;
namespace {
void check(bool ok, const char* msg) {
    if (!ok)
        throw std::runtime_error(msg);
}
void milestone(const char* msg) {
    std::cout << msg << std::endl;
}
void refused(auto action) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("expected refusal");
}
void eventually(const char* waiting_for, auto fn) {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!fn()) {
        check(std::chrono::steady_clock::now() < end, waiting_for);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
xlink_canonical_record_t record(bool group = false) {
    static uint8_t payload[] = {1, 2, 3, 4};
    xlink_canonical_record_t r{};
    r.kind = group ? XLINK_CANONICAL_GROUP_SAMPLE : XLINK_CANONICAL_REQUEST;
    r.domain = 1;
    r.source = 1;
    r.source_endpoint = 10;
    r.source_generation = 7;
    r.destination = group ? 1001 : 2;
    r.destination_endpoint = group ? 50 : 11;
    r.target_generation = 9;
    r.traffic_class = group ? 1 : 2;
    r.payload = payload;
    r.payload_size = 4;
    if (group)
        r.identity.sequence = 1;
    else
        r.identity.rpc = {1, 7, 3};
    return r;
}
void bind(NetworkRouter& r, const NetworkPlan& p, StationId s, uint64_t t) {
    for (auto& [ch, c] : p.channels)
        if (c.a == s || c.b == s)
            r.bind(ch, c.generation, {0, true, true, true}, t);
}
void fault_cases(const Deployment& d) {
    constexpr uint64_t t = 20000, deadline = t + 10000;
    auto request = record();
    auto p = d.network;
    std::vector<Frame> frames;
    std::optional<Frame> refused_frame;
    bool block = true;
    NetworkRouter origin(p, {1, 1}, t,
                         [&](auto& f, auto ddl) {
                             check(ddl == deadline, "egress extended absolute deadline");
                             if (block) {
                                 refused_frame = f;
                                 return SubmitStatus::Busy;
                             }
                             if (frames.empty())
                                 check(refused_frame && f.data == refused_frame->data &&
                                           f.can == refused_frame->can &&
                                           f.size == refused_frame->size,
                                       "busy retry changed first frame");
                             frames.push_back(f);
                             return SubmitStatus::DriverAccepted;
                         },
                         {});
    bind(origin, *p, {1, 1}, t);
    check(origin.originate(request, 0, deadline, t) == XLINK_OK, "originate limited request");
    origin.step(t);
    check(frames.empty(), "busy driver consumed frame");
    block = false;
    origin.step(t + 100);
    check(!frames.empty(), "no frames after driver writable");
    unsigned forwarded{};
    NetworkRouter relay(p, {1, 10}, t,
                        [&](auto&, auto) {
                            ++forwarded;
                            return SubmitStatus::DriverAccepted;
                        },
                        {});
    bind(relay, *p, {1, 10}, t);
    xlink_status_t last{};
    auto local_tx = frames.front();
    local_tx.flags |= LocalTx;
    bool ignored{};
    check(relay.feed(local_tx, t + 110, ignored) == XLINK_DENIED, "submitted TX entered RX");
    for (auto& f : frames) {
        f.flags |= LocalEcho; // Another SocketCAN socket on the same host.
        bool consumed{};
        last = relay.feed(f, t + 110, consumed);
        check(consumed, "frame refused");
    }
    check(relay.snapshot().at("channels")[0].at("frames_received") == frames.size(),
          "co-located peer frames were discarded");
    relay.step(t + 110);
    check(last == XLINK_DENIED && forwarded == 0, "zero hops forwarded");
    milestone("NW-03 hop limit and NW-04 busy driver");
    auto candidate = d.document;
    candidate["network"]["rpc"][0]["lease_us"] = 1000;
    auto leased = Deployment::parse(candidate);
    NetworkRouter expire(leased.network, {1, 1}, t, {}, {});
    bind(expire, *leased.network, {1, 1}, t);
    check(expire.originate(request, 2, deadline, t + 1000) == XLINK_NOT_FOUND, "lease boundary");
    auto before = frames.size();
    check(origin.originate(request, 2, deadline, t + 120) == XLINK_OK,
          "queue before generation change");
    origin.closeChannel(1, t + 120);
    origin.step(t + 121);
    refused([&] {
        origin.bind(1, p->channels.at(1).generation, {t + 120, true, true, true}, t + 11000);
    });
    origin.bind(1, p->channels.at(1).generation + 1, {t + 120, true, true, true}, t + 11000);
    origin.step(t + 11000);
    check(frames.size() == before, "old work escaped to new generation");
    milestone("NW-05 route lease and NW-10 generation fence");

    candidate = d.document;
    candidate["network"]["slots"] = 2;
    candidate["devices"][0]["runtimes"][0]["nodes"][0]["endpoints"].push_back(50);
    candidate["network"]["groups"][0]["subscribers"].push_back({1, 1});
    auto multicast = Deployment::parse(candidate);
    unsigned local{}, outputs{};
    NetworkRouter root(
        multicast.network, {1, 1}, t,
        [&](auto&, auto) {
            ++outputs;
            return SubmitStatus::DriverAccepted;
        },
        [&](auto&, auto) {
            ++local;
            return XLINK_OK;
        });
    bind(root, *multicast.network, {1, 1}, t);
    check(root.originate(request, 2, deadline, t) == XLINK_OK, "reserve existing slot");
    auto group = record(true);
    check(root.originate(group, 2, deadline, t) == XLINK_BUSY, "tree partially admitted");
    root.step(t);
    check(!local && outputs, "refused tree had local effect");
    check(root.originate(group, 2, deadline, t + 1) == XLINK_OK, "tree retry failed");
    check(root.originate(group, 2, deadline, t + 1) == XLINK_DUPLICATE, "duplicate tree accepted");
    root.step(t + 1);
    check(local == 1, "multicast local copies mismatch");
    milestone("NW-06 duplicate and NW-07 atomic fan-out");

    unsigned sent_frames{};
    NetworkRouter paced(p, {1, 1}, t,
                        [&](auto&, auto) {
                            ++sent_frames;
                            return SubmitStatus::DriverAccepted;
                        },
                        {});
    bind(paced, *p, {1, 1}, t);
    for (unsigned i = 0; i < 2; ++i) {
        check(paced.originate(request, 2, deadline, t) == XLINK_OK, "burst admission");
        paced.step(t);
    }
    auto full_burst = sent_frames;
    check(full_burst > 0 && paced.originate(group, 2, deadline, t) == XLINK_OK,
          "group not queued behind burst");
    paced.step(t);
    paced.step(deadline);
    check(sent_frames == full_burst &&
              paced.snapshot().at("recent").back().at("status") == "timeout",
          "source exceeded rate or extended group deadline");
    auto refill = t + p->channels.at(1).period_us;
    group.identity.sequence++;
    check(paced.originate(group, 2, refill + p->residence_us, refill) == XLINK_OK,
          "group refused after refill");
    paced.step(refill);
    check(sent_frames > full_burst, "no group frames after refill");
}
void deployments(const Deployment& d) {
    auto mutate = [&](auto edit) {
        auto doc = d.document;
        edit(doc);
        refused([&] { Deployment::parse(doc); });
    };
    mutate([](Json& j) { j["network"]["rpc"][0]["feedback"] = {3, 1}; });
    mutate([](Json& j) { j["network"]["rpc"][0]["hop_limit"] = 1; });
    mutate([](Json& j) { j["network"]["rpc"][0]["deadline_us"] = 100; });
    mutate([](Json& j) { j["network"]["channels"][0]["requires"] = {"authenticated"}; });
    mutate([](Json& j) {
        j["network"]["channels"][0]["can_ba"] = j["network"]["channels"][0]["can_ab"];
    });
    mutate([](Json& j) {
        j["devices"][0]["runtimes"].push_back(j["devices"].back()["runtimes"][0]);
        j["devices"].erase(j["devices"].end() - 1);
        auto g = j["network"]["gateways"][0];
        g["upstream"] = 3;
        g["downstream"] = 2;
        j["network"]["gateways"].push_back(g);
    });
    auto spec = NetworkExperiment{1, 0, {1, 2, 3, 4}, "", true};
    auto a = run_network_lab(d, spec);
    check(a == run_network_lab(d, spec), "virtual schedule is not reproducible");
    check(a["remote_outcome"] == "reported_success" && a["response_hex"] == "01020304" &&
              a["discarded_responses"] == 1 && a["rejected_frames"] == 0,
          "mixed CAN replay failed");
    check(a["handlers"].size() == 1 && a["handlers"][0]["executions"] == 1,
          "duplicate routed RPC execution");
    for (auto& m : a["messages"])
        check(m["transaction_id"] == 0 && m["requester_generation"] == 7,
              "same-domain identity changed");
    spec.service = 2;
    spec.authorization = "lab-read-motor";
    auto b = run_network_lab(d, spec);
    check(b["remote_outcome"] == "reported_success" && b["handlers"][0]["service"] == 3 &&
              b["handlers"][0]["executions"] == 1 && b["associations"].size() == 1,
          "cross-domain RPC not associated");
    auto link = b["associations"][0];
    check(link["upstream_generation"] == 9 && link["downstream_generation"] == 12,
          "gateway evidence missing distinct generations");
    spec.authorization.clear();
    auto denied = run_network_lab(d, spec);
    check(denied["handlers"].empty() && denied["associations"].empty(),
          "unauthorized downstream request");
    spec = {0, 1, {1, 2, 3, 4}};
    auto g = run_network_lab(d, spec);
    check(g["completed"] && g["subscribers"].size() == 2, "multicast tree failed");
    milestone("NW-01 reused CAN IDs, NW-02 mixed three-hop RPC, NW-08 gateway association, NW-09 "
              "loop rejection");
}
void owners(const Deployment& d, const Path& db) {
    const auto& p = *d.network;
    using Ports = std::vector<PortConfig>;
    std::map<std::string, Ports> configs;
    std::map<std::string, std::unique_ptr<ITransportPort>> handles;
    std::mutex guard;
    for (auto& [ch, c] : p.channels) {
        auto cfg = [&](StationId id) {
            auto& s = p.stations.at(id);
            PortConfig port{"isolated-" + std::to_string(c.id) + "-" + std::to_string(id.second),
                            d.ingress(c.interface), PortMode::Participant,
                            NodeIdentity{id.first, id.second, s.generation}};
            configs[s.device].push_back(port);
            return port;
        };
        auto a = cfg(c.a), b = cfg(c.b);
        auto endpoints = make_virtual_can_pair(a, b, 1024);
        handles.emplace(a.source, std::move(endpoints.first));
        handles.emplace(b.source, std::move(endpoints.second));
    }
    SessionManager manager(
        [&](const PortConfig& port) {
            std::lock_guard lock(guard);
            return std::move(handles.at(port.source));
        },
        make_provider_wait);
    std::map<std::string, SessionId> sessions;
    std::atomic<uint64_t> trusted{};
    for (auto& [device, ports] : configs) {
        SessionConfig cfg{DeploymentSnapshot(d), ports};
        cfg.transactions = TransactionActivation{db, "fresh isolated endpoint pair"};
        cfg.routing.emplace();
        if (device == "Motor")
            cfg.routing->handlers[3] = [](std::span<const uint8_t> b) {
                return BusinessReply{0, Bytes(b.begin(), b.end())};
            };
        if (device == "Bridge") {
            cfg.routing->handlers[1] = [](std::span<const uint8_t> b) {
                return BusinessReply{0, Bytes(b.begin(), b.end())};
            };
            cfg.routing->authorize = [&](const ProxyRule& rule, auto, std::span<const uint8_t>,
                                         auto) -> std::optional<uint64_t> {
                if (rule.authorization == "lab-read-motor" && trusted.load())
                    return trusted.load();
                return {};
            };
        }
        auto s = manager.open(std::move(cfg));
        sessions[device] = s;
        manager.start(s);
    }
    for (auto& [_, s] : sessions)
        eventually("session did not bind",
                   [&] { return manager.networkSnapshot(s).at("active") == true; });
    auto origin = sessions.at("Host"), bridge = sessions.at("Bridge");
    for (unsigned id : {1, 2}) {
        trusted = transaction_now() + p.calls.at(id).deadline_us - 1000;
        auto submit = manager.submitRouted(origin, id, {1, 2, 3, 4});
        check(submit.at("generation") == 7, "wrong source epoch");
        eventually("live RPC did not settle", [&] {
            auto rows = manager.networkSnapshot(origin).at("rpc");
            for (auto& row : rows)
                if (row.at("service") == id && row.at("completions") == 1) {
                    check(row.at("response_hex") == "01020304" &&
                              row.at("remote_outcome") == "reported_success",
                          "live RPC response mismatch");
                    return true;
                }
            return false;
        });
    }
    // Both preceding requests used the same physical lanes. The test source must
    // respect their deployed token refill period before offering the next sample.
    uint32_t period{};
    for (auto channel : p.groups.at(1).tree)
        period = std::max(period, p.channels.at(channel).period_us);
    std::this_thread::sleep_for(std::chrono::microseconds(period));
    auto group = manager.publishGroup(origin, 1, {4, 3, 2, 1});
    check(group.at("state") == "locally_admitted", "missing local group evidence");
    eventually("live group subscribers did not adopt", [&] {
        return manager.networkSnapshot(bridge).at("local_group_adoptions") == 1 &&
               manager.networkSnapshot(sessions.at("Relay A")).at("local_group_adoptions") == 1;
    });
    check(manager.networkSnapshot(bridge).at("associations").size() == 1,
          "local gateway association not recorded");
    for (auto& [_, s] : sessions) {
        manager.stop(s);
        check(!manager.networkSnapshot(s).at("active").get<bool>(),
              "router still active after close");
    }
    check(manager.networkSnapshot(bridge).at("associations").size() == 1,
          "closed session lost proxy evidence");
    milestone("independent SessionManager owners, two relay routers and two-domain live proxy");
}
} // namespace
int main(int argc, char** argv) {
    auto tmp =
        std::filesystem::temp_directory_path() /
        ("xlink-s5-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        check(argc == 2, "pass network deployment");
        auto d = Deployment::load(argv[1]);
        deployments(d);
        fault_cases(d);
        owners(d, tmp / "epochs.db");
        std::filesystem::remove_all(tmp);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        std::filesystem::remove_all(tmp);
        return 1;
    }
}
