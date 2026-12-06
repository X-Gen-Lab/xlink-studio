#include "studio/runtime/session.hpp"
#include <chrono>
#include <iostream>
#include <thread>
using namespace studio;
using namespace std::chrono_literals;
int main(int argc, char** argv) try {
    if (argc != 3)
        throw std::invalid_argument("usage: studio_soak deployment.json wall_seconds");
    auto seconds = number(argv[2]);
    if (!seconds || seconds > 7 * 24 * 3600)
        throw std::invalid_argument("duration outside profile");
    auto d = Deployment::load(argv[1]);
    const auto& f = d.flow(70001);
    auto in = d.ingress(10);
    PortConfig tx{"soak-publisher", in, PortMode::Participant, NodeIdentity::from(f.source)};
    PortConfig rx{"soak-observer", in, PortMode::Observer};
    auto pair = make_virtual_can_pair(tx, rx, 128);
    SessionManager manager(
        [&](const auto& config) {
            return config.source == tx.source ? std::move(pair.first) : std::move(pair.second);
        },
        make_provider_wait);
    auto sender = manager.open({DeploymentSnapshot(d), {tx}, 8, 256});
    auto receiver = manager.open({DeploymentSnapshot(d), {rx}, 8, 256});
    manager.start(receiver);
    manager.start(sender);
    auto start = std::chrono::steady_clock::now(), end = start + std::chrono::seconds(seconds);
    uint32_t count = 0;
    uint64_t expected = 0;
    auto report = [&](const char* state) {
        const auto r = manager.inspect(receiver);
        std::cout << Json{{"state", state},
                          {"elapsed_wall_s", std::chrono::duration_cast<std::chrono::seconds>(
                                                 std::chrono::steady_clock::now() - start)
                                                 .count()},
                          {"target_wall_s", seconds},
                          {"samples", count},
                          {"driver_accepted", expected},
                          {"received", r.received},
                          {"event_drops", r.event_drops},
                          {"origin", "virtual_can_real_time"}}
                         .dump()
                  << std::endl;
    };
    report("running");
    while (std::chrono::steady_clock::now() < end) {
        auto wake = std::min(end, std::chrono::steady_clock::now() + 1s);
        SamplePublication request{70001, ++count, 1, 10000, 500000, 100000, {0x85, 0xff, 0x2d, 0}};
        auto job = manager.publish(sender, 10, request);
        if (job.wait_for(5s) != std::future_status::ready)
            throw std::runtime_error("Publication stalled");
        auto result = job.get();
        if (result.error || result.locally_released != 1)
            throw std::runtime_error("Publication failed");
        expected += result.driver_accepted;
        std::this_thread::sleep_until(wake);
        manager.takeEvents(sender, 256);
        manager.takeEvents(receiver, 256);
        if (count % 60 == 0)
            report("running");
    }
    auto grace = std::chrono::steady_clock::now() + 2s;
    while (manager.inspect(receiver).received < expected &&
           std::chrono::steady_clock::now() < grace)
        std::this_thread::sleep_for(1ms);
    manager.stop(sender);
    manager.stop(receiver);
    auto r = manager.inspect(receiver);
    if (r.received != expected || r.event_drops || r.state != SessionState::Closed)
        throw std::runtime_error("Receiver qualification mismatch");
    report("passed");
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
