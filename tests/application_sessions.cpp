#include "../ui/application/sessions.hpp"
#include <iostream>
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
    auto database = std::filesystem::temp_directory_path() /
                    ("studio-catalog-" + std::to_string(transaction_now()) + ".db");
    try {
        auto d = Deployment::load(argv[1]);
        auto& service = d.services.front();
        PortConfig port{"test", d.ingress(service.interface), PortMode::Participant,
                        NodeIdentity::from(service.source)};
        std::unique_ptr<ITransportPort> remote;
        ui::SessionController controller([&](const auto& cfg) {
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
        std::filesystem::remove(database);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        std::filesystem::remove(database);
        return 2;
    }
}
