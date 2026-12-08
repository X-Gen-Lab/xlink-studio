#include "studio/analysis/diagnostics.hpp"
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
        return {{"observations", seen},
                {"window_size", sorted.size()},
                {"window_min_us", sorted.front()},
                {"window_max_us", sorted.back()},
                {"window_peak_to_peak_us", sorted.back() - sorted.front()},
                {"p50_us", percentile(50)},
                {"p95_us", percentile(95)},
                {"p99_us", percentile(99)},
                {"observed_max_us", maximum}};
    }
};
struct FlowStats {
    uint64_t count{}, unseen{}, completed_segments{}, max_segments{}, backwards{};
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
Json observed_flow_intervals(const std::vector<std::shared_ptr<const Observation>>& rows,
                             const Deployment& d) {
    std::map<std::pair<IngressIdentity, uint32_t>, FlowStats> stats;
    for (const auto& row : rows) {
        auto ingress = row->raw.ingress;
        if (row->state == "capture_gap") {
            for (auto& [key, flow] : stats)
                if (!ingress.interface || key.first == ingress)
                    flow.previous.reset();
        } else if (row->state == "decoded") {
            auto& flow = stats[{d.resolve(ingress), row->detail.at("flow").get<uint32_t>()}];
            ++flow.count;
            if (flow.previous && row->raw.us >= *flow.previous)
                flow.periods.add(row->raw.us - *flow.previous);
            flow.previous = row->raw.us;
        }
    }
    Json result = Json::array();
    for (const auto& [key, f] : stats)
        result.push_back({{"id", key.second},
                          {"interface", key.first.interface},
                          {"link_generation", key.first.link_generation},
                          {"decoded", f.count},
                          {"arrival_interval", f.periods.summary()}});
    return result;
}
Json analyze(const Path& path) {
    Replay replay(path);
    const auto& d = replay.deployment();
    LinkTraffic traffic(d);
    std::deque<Json> timeline;
    uint64_t omitted{};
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
        if (o.state != "segment" && o.state != "unmapped") {
            Json entry = {{"record", o.raw.id},
                          {"capture_us", o.raw.us},
                          {"state", o.state},
                          {"interface", ingress.interface},
                          {"link_generation", ingress.link_generation}};
            for (const auto* field :
                 {"flow", "source_node", "source_generation", "destination_node", "domain",
                  "transaction_id", "source_records"})
                if (o.detail.contains(field))
                    entry[field] = o.detail.at(field);
            if (timeline.size() == 256) {
                ++omitted;
                timeline.pop_front();
            }
            timeline.push_back(std::move(entry));
        }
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
        if (s.previous && o.raw.us >= *s.previous)
            s.periods.add(o.raw.us - *s.previous);
        else if (s.previous)
            ++s.backwards;
        if (o.detail.contains("source_records")) {
            uint64_t segments = o.detail.at("source_records").size();
            s.completed_segments += segments;
            s.max_segments = std::max(s.max_segments, segments);
        }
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
            if (o.raw.us >= it->second)
                s.rtt.add(o.raw.us - it->second);
            requests.erase(it);
            order.erase(std::find(order.begin(), order.end(), k));
        } else
            ++unpaired;
    });
    while (auto f = replay.next()) {
        clock = f->us;
        traffic.add(*f);
        session.process(*f);
    }
    Json result = {{"complete", replay.info().complete},
                   {"records", replay.info().frames},
                   {"capture_session", replay.session_identity()},
                   {"source", replay.source()},
                   {"deployment_digest", content_digest(d.document)},
                   {"links", traffic.report()},
                   {"timeline", timeline},
                   {"timeline_older_entries", omitted},
                   {"time_basis", "capture_local"},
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
                    {"link_generation", ingress.link_generation},
                    {"completed_message_frames", s.completed_segments},
                    {"max_frames_per_message", s.max_segments},
                    {"clock_regressions", s.backwards},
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
                    {"silence_at_end_us", clock >= t ? Json(clock - t) : Json(nullptr)},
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
