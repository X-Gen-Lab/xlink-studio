#include "studio/runtime/transport_port.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#ifdef STUDIO_QT_IO
#include <QCoreApplication>
#endif

using namespace studio;

static void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

int main(int argc, char** argv) {
#ifdef STUDIO_QT_IO
    QCoreApplication app(argc, argv);
#endif
    if (argc != 2)
        return 2;
    try {
        IngressIdentity left{1, 10}, right{2, 90};
        auto a = open_transport_port({argv[1], left, PortMode::Participant});
        auto b = open_transport_port({argv[1], right, PortMode::Participant});
        auto observer = open_transport_port({argv[1], {3, 1}, PortMode::Observer});
        require(!a->capabilities().tx_completion && !b->capabilities().tx_completion,
                "native adapter advertised unavailable completion");

        Frame outbound;
        outbound.can = 0x08000123;
        outbound.size = 8;
        outbound.dlc = 8;
        outbound.data = {4, 3, 2, 1, 0x85, 0xff, 0x2d, 0};
        require(observer->submit(outbound, {1, 1}, 0, 100).status == SubmitStatus::Denied,
                "observer was able to transmit");
        require(a->submit(outbound, {1, 2}, 100, 100).status == SubmitStatus::Expired,
                "exact deadline did not fence transmission");

        auto exchange = [&](ITransportPort& tx, ITransportPort& rx, IngressIdentity expected,
                            TxTicket ticket) {
            auto accepted = tx.submit(outbound, ticket, 10, 100);
            require(accepted.ticket == ticket && accepted.status == SubmitStatus::DriverAccepted,
                    "submission was not accepted");
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            bool received{};
            do {
                rx.poll(
                    [&](const Frame& frame) {
                        require(frame.ingress == expected && frame.can == outbound.can &&
                                    frame.size == outbound.size && frame.data == outbound.data,
                                "receive frame or scope differs");
                        require(!received, "receive budget exceeded");
                        received = true;
                        return true;
                    },
                    20, 1);
                if (!received && tx.drain() == DrainStatus::Faulted)
                    throw std::runtime_error("transport faulted");
                if (!received)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
            } while (!received && std::chrono::steady_clock::now() < end);
            require(received, "peer did not receive frame");
        };
        exchange(*a, *b, right, {1, 3});
        outbound.data[0] = 5;
        exchange(*b, *a, left, {2, 1});
        outbound.data[0] = 6;
        exchange(*a, *b, right, {1, 4});

        for (auto* port : {a.get(), b.get(), observer.get()}) {
            port->stopIngress();
            require(port->submit(outbound, {1, 5}, 0, 100).status == SubmitStatus::Denied,
                    "closed producer transmitted");
            auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            auto drain = port->drain();
            while (drain == DrainStatus::Pending && std::chrono::steady_clock::now() < end) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                drain = port->drain();
            }
            require(drain == DrainStatus::Drained, "port failed to drain");
            port->close();
            port->poll(
                [](const Frame&) -> bool {
                    throw std::runtime_error("late input reached closed session");
                },
                20, 1);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
