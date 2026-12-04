#include "studio/runtime/session.hpp"
#include <QCoreApplication>
#include <chrono>
#include <iostream>
#include <thread>

using namespace studio;
using namespace std::chrono_literals;
namespace {
void require(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
} // namespace
int main(int argc, char** argv) try {
    QCoreApplication app(argc, argv);
    auto doc = Deployment::example().document;
    auto reply = doc["flows"][0];
    reply["id"] = 70002;
    reply["can_id"] = 134218020;
    std::swap(reply["source"], reply["destination"]);
    doc["flows"].push_back(reply);
    auto d = Deployment::parse(doc);
    SessionManager manager(open_transport_port, make_provider_wait);
    auto session = [&](std::string uri, uint32_t flow) {
        PortConfig port{std::move(uri), d.ingress(1), PortMode::Participant,
                        NodeIdentity::from(d.flow(flow).source)};
        auto id = manager.open({DeploymentSnapshot(d), {port}});
        manager.start(id);
        return id;
    };
    bool invalid_refused{};
    try {
        session("qtcan://virtualcan/missing-channel", 70001);
    } catch (const std::exception&) {
        invalid_refused = true;
    }
    require(invalid_refused, "unknown virtual interface fell back to another channel");
    // The first participant leaves while the second is still receiving. Both
    // sessions then close and a fresh generation reconnects in the same process.
    for (int i = 0; i < 2; ++i) {
        auto first = session("qtcan://virtualcan/can0", 70001);
        auto second = session("qtcan://virtualcan/can0", 70002);
        auto exchange = [&](SessionId sender, SessionId peer, uint32_t flow) {
            SamplePublication p;
            p.flow = flow;
            p.payload = {0x85, 0xff, 0x2d, 0};
            p.residence_us = 100000;
            p.sequence = 1;
            p.count = 3;
            p.period_us = 20000;
            auto previous = manager.inspect(peer).received;
            auto release = manager.publish(sender, 1, p).get();
            require(!release.error && release.driver_accepted == 3, "local handoff failed");
            auto deadline = std::chrono::steady_clock::now() + 2s;
            while (manager.inspect(peer).received < previous + 2 &&
                   std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(2ms);
            Engine observer(d);
            bool matched{};
            for (auto& e : manager.takeEvents(peer, 128))
                if (auto* f = std::get_if<Frame>(&e)) {
                    auto row = observer.ingest(*f);
                    matched |= row.state == "decoded" && row.detail["flow"] == flow &&
                               row.detail["fields"][0]["raw"] == -123;
                }
            require(matched, "peer failed to decode after reconnect");
        };
        exchange(first, second, 70001);
        manager.close(first);
        auto replacement = session("qtcan://virtualcan/can0", 70001);
        exchange(second, replacement, 70002);
        manager.close(replacement);
        manager.close(second);
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
