#include "studio/runtime/participant.hpp"
#include <iostream>
#include <stdexcept>

using namespace studio;

static void require(bool condition, const char* text) {
    if (!condition)
        throw std::runtime_error(text);
}
int main() {
    try {
        const auto d = Deployment::example();
        for (auto capacity : {1, 3}) {
            auto channel = d.ingress(1);
            auto ports = make_virtual_can_pair({"", channel, PortMode::Participant},
                                               {"", channel, PortMode::Observer}, capacity);
            SamplePublication request;
            request.flow = 70001;
            request.sequence = 11;
            request.count = 3;
            request.residence_us = 100000;
            request.payload = {0x85, 0xff, 0x2d, 0};
            VirtualClock clock;
            auto summary = publish_sample(
                d, channel, *ports.first, request, [](const Frame&) { return true; }, &clock);
            require(summary.locally_released == static_cast<uint32_t>(capacity) &&
                        summary.driver_accepted == static_cast<uint64_t>(capacity),
                    "virtual delivery did not respect queue capacity");
            require(capacity == 1 ? summary.error == "timeout" : !summary.error,
                    "virtual backpressure must expire at the deadline");
            if (capacity == 1)
                require(clock.now() == 110000, "timeout changed with virtual clock");
            Engine observer(d);
            uint32_t sequence = 11;
            ports.second->poll(
                [&](const Frame& frame) {
                    auto decoded = observer.ingest(frame);
                    require(decoded.state == "decoded" &&
                                decoded.detail["sequence"] == sequence++ &&
                                decoded.detail["fields"][0]["raw"] == -123,
                            "virtual transport did not deliver through the production decoder");
                    return true;
                },
                clock.now(), 4);
            require(sequence == 11 + static_cast<uint32_t>(capacity), "missing accepted frame");
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
