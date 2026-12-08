#include "../ui/application/record_query.hpp"
#include "studio/application/connection_capability.hpp"
#include "studio/application/session_catalog.hpp"
#include <iostream>
#include <random>
using namespace studio;
namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
template <class F> void denied(F action) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("expected rejection");
}
} // namespace
int main(int argc, char** argv) {
    if (argc != 2)
        return 1;
    std::random_device random;
    Path dir;
    do {
        dir = std::filesystem::temp_directory_path() /
              ("studio-catalog-" + std::to_string(random()) + "-" + std::to_string(random()));
    } while (!std::filesystem::create_directory(dir));
    auto database = dir / "generation.sqlite";
    try {
        studio::SessionCatalog inputs;
        auto observed = Deployment::example();
        for (const auto& p : providers())
            if (!p.raw_send)
                require(configure_send(CapabilityKind::RawTransmit, p, observed, 1).availability ==
                            CapabilityAvailability::Unavailable,
                        "read-only provider");
        Simulation sim;
        sim.count = 100000;
        auto oneInput = inputs.startInput(observed, "virtual", {}, {}, sim, 0, {});
        auto twoInput = inputs.startInput(observed, "virtual", {}, {}, sim, 0, {});
        require(oneInput.first != twoInput.first &&
                    inputs.input(oneInput.first)->worker != inputs.input(twoInput.first)->worker,
                "simultaneous input isolation");
        oneInput.second->requestStop();
        oneInput.second->stop();
        require(twoInput.second->running, "stopping one input interrupted the other");
        inputs.poll();
        require(inputs.input(oneInput.first)->worker == oneInput.second,
                "recently completed input lost its view");
        ui::RecordQuery lookup;
        lookup.request(dir / "first-missing-archive", 1, 0, 1);
        lookup.poll();
        lookup.invalidate();
        lookup.request(dir / "second-missing-archive", 1, 4, 2);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        std::optional<ui::RecordQuery::Result> latest;
        while (!latest && std::chrono::steady_clock::now() < deadline) {
            latest = lookup.poll();
            std::this_thread::yield();
        }
        require(latest && latest->start == 4 && !latest->error.empty(),
                "stale archive error published");
        inputs.stopInputs();
        sim.count = 2200;
        sim.period_us = 1;
        auto shortRun = inputs.startInput(observed, "virtual", {}, {}, sim, 0, {});
        while (shortRun.second->running)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        uint64_t first{}, second{};
        auto batch = shortRun.second->read(first, 3);
        auto other = shortRun.second->read(second, 1);
        require(batch.missed > 0 && batch.missed == other.missed && batch.rows.size() == 3 &&
                    other.rows.size() == 1 && batch.rows.front() == other.rows.front() &&
                    first == second + 2,
                "bounded independent observation cursors");
        uint64_t wholeCursor{};
        auto whole = shortRun.second->read(wholeCursor, 2048);
        auto timing = observed_flow_intervals(whole.rows, observed);
        require(timing.size() == 1 && timing[0]["decoded"] == 2048 &&
                    timing[0]["arrival_interval"]["p50_us"] == 1,
                "retained live period comparison");
        const auto& sampleFlow = observed.flows.front();
        auto iface = observed.interfaces.front().id;
        PortConfig tx{"sample-source", observed.ingress(iface), PortMode::Participant,
                      NodeIdentity::from(sampleFlow.source)};
        std::unique_ptr<ITransportPort> otherPort;
        studio::SessionCatalog sampleController([&](const auto& cfg) {
            auto pair =
                make_virtual_can_pair(cfg, {"monitor", cfg.ingress, PortMode::Observer}, 128);
            otherPort = std::move(pair.second);
            return std::move(pair.first);
        });
        auto sampleId = sampleController.attachSample(observed, tx, sampleFlow.id);
        auto grants = sampleController.host().capabilities(sampleId);
        require(!send_constraint(grants, CapabilityKind::SamplePublish, iface, true, false),
                "scoped publication grant");
        require(send_constraint(grants, CapabilityKind::SamplePublish, iface, false, false) &&
                    send_constraint(grants, CapabilityKind::RawTransmit, iface, true, false) &&
                    send_constraint(grants, CapabilityKind::SamplePublish, iface, true, true) &&
                    send_constraint(grants, CapabilityKind::SamplePublish, iface + 1, true, false),
                "context or grant bypass");
        SamplePublication request{sampleFlow.id,        1, 1, 10000, 500000, 100000,
                                  {0x85, 0xff, 0x2d, 0}};
        auto released = sampleController.host().publish(sampleId, iface, request).get();
        require(!released.error && released.locally_released == 1, "SAMPLE grant does not deliver");
        ++request.flow;
        denied([&] { sampleController.host().publish(sampleId, iface, request); });
        sampleController.detach(sampleId);
        auto d = Deployment::load(argv[1]);
        auto& service = d.services.front();
        PortConfig port{"test", d.ingress(service.interface), PortMode::Participant,
                        NodeIdentity::from(service.source)};
        std::unique_ptr<ITransportPort> remote;
        studio::SessionCatalog controller([&](const auto& cfg) {
            auto pair = make_virtual_can_pair(
                cfg,
                {"peer", cfg.ingress, PortMode::Participant, NodeIdentity::from(service.target)},
                32);
            remote = std::move(pair.second);
            return std::move(pair.first);
        });
        auto a = controller.attach(d, port, "isolated", database),
             b = controller.attach(d, port, "isolated", database);
        require(a == b && controller.catalog().size() == 1, "shared ownership");
        denied([&] { controller.attach(d, port, "different grant", database); });
        controller.detach(a);
        require(controller.host().inspect(b).state == SessionState::Running,
                "remaining attachment lost its owner");
        controller.detach(b);
        denied([&] { controller.host().inspect(b); });
        auto n = *port.local_node;
        denied([&] {
            controller.attachRaw(d, port, {service.interface, n, service.forward_can, false});
        });
        auto raw = controller.attachRaw(d, port, {service.interface, n, 17, false});
        Frame f;
        f.can = 18;
        f.dlc = f.size = 1;
        f.data[0] = 21;
        denied([&] {
            controller.host().submitRaw(raw, service.interface, f, transaction_now() + 100000);
        });
        f.can = 17;
        require(controller.host()
                        .submitRaw(raw, service.interface, f, transaction_now() + 100000)
                        .status == SubmitStatus::DriverAccepted,
                "declared raw handoff");
        require(controller.host().submitRaw(raw, service.interface, f, 0).status ==
                    SubmitStatus::Expired,
                "expired handoff");
        controller.poll();
        auto one = controller.events(raw, 0, 10), two = controller.events(raw, 0, 10);
        require(one.events.size() == 1 && two.cursor == one.cursor && !two.missed,
                "independent subscriptions");
        controller.detach(raw);
        std::filesystem::remove_all(dir);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        std::filesystem::remove_all(dir);
        return 2;
    }
}
