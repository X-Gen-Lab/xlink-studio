#include "studio/analysis/query.hpp"
#include "studio/analysis/signals.hpp"
#include <iostream>
using namespace studio;
int main() {
    auto tmp = std::filesystem::temp_directory_path() /
               ("xlink-monitor-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        auto d = Deployment::example();
        Observation o;
        o.raw.ingress = d.ingress(d.interfaces.front().id);
        o.state = "decoded";
        o.detail = {{"domain", 1},
                    {"source_node", 20},
                    {"destination_node", 10},
                    {"fields", Json::array({{{"name", "speed"}, {"value", 1001}}})}};
        o.detail["source_generation"] = 7;
        o.detail["destination_generation"] = 8;
        if (!TrafficQuery("identity == \"1/20/7\"").matches(o, d) ||
            TrafficQuery("identity == \"1/20/8\"").matches(o, d))
            return 14;
        SignalStore signals(3);
        o.detail["flow"] = 70;
        auto interface = o.raw.ingress.interface;
        SignalKey signal{interface, 70, "speed"};
        for (unsigned i = 0; i < 4; ++i) {
            o.raw.us = i;
            if (i == 3)
                signals.gap(interface);
            signals.append(o);
        }
        auto samples = signals.recent(signal, 10000, 100);
        if (samples.size() != 3 || samples.front().us != 1 || !samples.back().gap)
            return 12;
        if (!signals.recent({uint16_t(interface + 1), 70, "speed"}, 10000, 100).empty())
            return 13;
        if (!TrafficQuery("domain == 1 && node == 20 && signal.speed > 1000 && direction == RX")
                 .matches(o, d) ||
            TrafficQuery("node != 10").matches(o, d) ||
            TrafficQuery("signal.missing > 2").matches(o, d))
            return 1;
        for (auto invalid :
             {"node == \"20\"", "nope == 1", "domain == 1 &&", "signal.speed > true"}) {
            try {
                TrafficQuery q(invalid);
                return 2;
            } catch (const std::invalid_argument&) {
            }
        }
        {
            Recorder record(tmp, d, "virtual");
            for (unsigned i = 1; i <= 12032; ++i) {
                Frame f;
                f.id = f.us = i;
                f.ingress = o.raw.ingress;
                f.can = i;
                record.append(f);
            }
            record.finish();
        }
        for (auto id : {1, 4096, 12032}) {
            auto f = archive_frame(tmp, id);
            if (!f || f->id != id || f->can != id)
                return 3;
        }
        std::filesystem::remove(tmp / "index.sqlite");
        auto f = archive_frame(tmp, 4097);
        if (!f || f->can != 4097 || archive_frame(tmp, 12033))
            return 4;
        std::filesystem::remove_all(tmp);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what();
        std::filesystem::remove_all(tmp);
        return 5;
    }
}
