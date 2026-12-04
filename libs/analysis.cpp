#include "studio/host.hpp"
#include <algorithm>
#include <deque>
#include <map>
#include <tuple>
namespace studio {
namespace {
struct Samples {
    std::deque<uint64_t> window;
    uint64_t seen{}, maximum{};
    void add(uint64_t value) {
        if (window.size() == 1024)
            window.pop_front();
        window.push_back(value);
        maximum = std::max(maximum, value);
        ++seen;
    }
    Json summary() const {
        if (window.empty())
            return nullptr;
        std::vector<uint64_t> sorted(window.begin(), window.end());
        std::sort(sorted.begin(), sorted.end());
        auto percentile = [&](size_t p) { return sorted[(p * sorted.size() + 99) / 100 - 1]; };
        return {{"observations", seen},     {"window_size", sorted.size()},
                {"p50_us", percentile(50)}, {"p95_us", percentile(95)},
                {"p99_us", percentile(99)}, {"observed_max_us", maximum}};
    }
};
struct FlowStats {
    uint64_t count{}, unseen{};
    std::optional<uint64_t> previous;
    std::optional<uint32_t> sequence;
    Samples periods, rtt;
};
using Key = std::tuple<IngressIdentity, Address, Address, uint64_t>;
Key key(IngressIdentity ingress, const Flow& f, uint64_t transaction) {
    bool reply = f.kind == "RESPONSE";
    auto& a = reply ? f.destination : f.source;
    auto& b = reply ? f.source : f.destination;
    return {ingress, a, b, transaction};
}
} // namespace
Json analyze(const Path& path) {
    Replay replay(path);
    const auto& d = replay.deployment();
    std::map<uint32_t, const Flow*> flows;
    for (auto& f : d.flows)
        flows.emplace(f.id, &f);
    std::map<std::pair<IngressIdentity, uint32_t>, FlowStats> stats;
    std::map<std::string, uint64_t> states;
    std::map<Key, uint64_t> requests;
    std::deque<Key> order;
    uint64_t unpaired{}, evicted{}, repeated{}, clock{};
    std::map<std::pair<IngressIdentity, Address>, uint64_t> observed;
    Session session(d, [&](const Observation& o) {
        ++states[o.state];
        auto ingress = o.raw.ingress;
        if (o.state == "capture_gap") {
            auto affected = [=](IngressIdentity source) {
                return !ingress.interface || source == ingress;
            };
            std::erase_if(requests,
                          [&](const auto& entry) { return affected(std::get<0>(entry.first)); });
            std::erase_if(order, [&](const auto& entry) { return affected(std::get<0>(entry)); });
            std::erase_if(observed, [&](const auto& entry) { return affected(entry.first.first); });
            for (auto& [subject, s] : stats) {
                if (affected(subject.first)) {
                    s.previous.reset();
                    s.sequence.reset();
                }
            }
            return;
        }
        if (o.state != "decoded")
            return;
        auto id = o.detail.at("flow").get<uint32_t>();
        auto& s = stats[{ingress, id}];
        const Flow& f = *flows.at(id);
        ++s.count;
        auto source = f.source;
        source.endpoint = 0;
        observed[{ingress, source}] = o.raw.us;
        if (s.previous)
            s.periods.add(o.raw.us - *s.previous);
        s.previous = o.raw.us;
        if (f.kind == "SAMPLE") {
            uint32_t seq = o.detail.at("sequence");
            if (s.sequence) {
                uint32_t distance = seq - *s.sequence;
                if (distance > 1 && distance < 0x80000000u)
                    s.unseen += distance - 1;
            }
            s.sequence = seq;
            return;
        }
        auto k = key(ingress, f, o.detail.at("transaction_id"));
        if (f.kind == "REQUEST") {
            if (requests.contains(k)) {
                ++repeated;
                return;
            }
            if (order.size() == 256) {
                requests.erase(order.front());
                order.pop_front();
                ++evicted;
            }
            order.push_back(k);
            requests.emplace(k, o.raw.us);
        } else if (auto it = requests.find(k); it != requests.end()) {
            s.rtt.add(o.raw.us - it->second);
            requests.erase(it);
            order.erase(std::find(order.begin(), order.end(), k));
        } else
            ++unpaired;
    });
    while (auto f = replay.next()) {
        clock = f->us;
        session.process(*f);
    }
    Json result = {{"complete", replay.info().complete},
                   {"records", replay.info().frames},
                   {"capture_drops", replay.info().gaps},
                   {"observation_counts", states},
                   {"outstanding_requests", requests.size()},
                   {"unpaired_responses", unpaired},
                   {"request_repeats", repeated},
                   {"correlation_evictions", evicted},
                   {"flows", Json::array()},
                   {"nodes", Json::array()}};
    for (auto& [key, s] : stats) {
        const auto& [ingress, id] = key;
        Json row = {{"id", id},
                    {"decoded", s.count},
                    {"unobserved_sequences", s.unseen},
                    {"arrival_interval", s.periods.summary()},
                    {"request_to_response", s.rtt.summary()}};
        if (ingress.interface)
            row["interface"] = ingress.interface;
        result["flows"].push_back(std::move(row));
    }
    for (auto& [key, t] : observed) {
        const auto& [ingress, id] = key;
        Json row = {{"domain", id.domain},
                    {"node", id.node},
                    {"last_observed_us", t},
                    {"silence_at_end_us", clock - t},
                    {"identity_basis", "declared mapping, observed traffic"}};
        if (ingress.interface) {
            row["generation"] = id.generation;
            row["interface"] = ingress.interface;
        }
        result["nodes"].push_back(std::move(row));
    }
    return result;
}
} // namespace studio
