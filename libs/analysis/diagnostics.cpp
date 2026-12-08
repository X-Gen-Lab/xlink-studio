#include "studio/analysis/diagnostics.hpp"
#include "studio/services/topology.hpp"

namespace studio {
LinkTraffic::LinkTraffic(const Deployment& d) {
    if (d.network)
        for (const auto& [_, c] : d.network->channels)
            for (auto can : {c.ab, c.ba})
                costs_.emplace(std::pair{c.interface, can},
                               Cost{c.frame_us, c.link_generation, c.fd});
}
void LinkTraffic::add(const Frame& f) {
    if (f.flags & (LocalTx | LocalEcho | Tick))
        return;
    if (links_.size() == 256 && !links_.contains(f.ingress)) {
        ++untracked_;
        return;
    }
    auto& w = links_[f.ingress];
    if (f.flags & Gap) {
        w.gaps += f.lost;
        return;
    }
    if (!w.frames)
        w.first = f.us;
    else {
        if (f.us < w.last)
            ++w.regressions;
        auto cost = costs_.find({f.ingress.interface, f.can});
        if (cost != costs_.end() && cost->second.generation == f.ingress.link_generation &&
            f.media.index() == 0 && (f.flags & Extended) && !(f.flags & (Error | RTR)) &&
            bool(f.flags & FD) == cost->second.fd) {
            ++w.costed;
            w.cost_us += cost->second.us;
        }
    }
    w.last = f.us;
    ++w.frames;
    w.bytes += f.bytes().size();
}
Json LinkTraffic::report() const {
    auto rows = Json::array();
    for (const auto& [key, w] : links_) {
        bool timed = w.frames > 1 && !w.regressions && w.last > w.first;
        double span = timed ? double(w.last - w.first) : 0;
        rows.push_back(
            {{"interface", key.interface},
             {"link_generation", key.link_generation},
             {"observed_frames", w.frames},
             {"payload_bytes", w.bytes},
             {"gap_frames", w.gaps},
             {"clock_regressions", w.regressions},
             {"observed_frames_per_s", timed ? Json((w.frames - 1) * 1e6 / span) : Json(nullptr)},
             {"modeled_load_percent", timed && !w.gaps && w.costed == w.frames - 1
                                          ? Json(100 * w.cost_us / span)
                                          : Json(nullptr)},
             {"measured_bus_load_percent", nullptr}});
    }
    if (untracked_)
        rows.push_back({{"interface", nullptr},
                        {"records_outside_link_capacity", untracked_},
                        {"measured_bus_load_percent", nullptr},
                        {"modeled_load_percent", nullptr}});
    return rows;
}
Json compare_diagnostics(const Json& current, const Json& reference) {
    bool comparable = current.at("deployment_digest") == reference.at("deployment_digest");
    Json rows = Json::array();
    if (comparable) {
        using Key = std::tuple<uint16_t, uint64_t, uint32_t>;
        auto key = [](const Json& f) -> Key {
            return {f.value("interface", uint16_t{}), f.value("link_generation", uint64_t{}),
                    f.at("id").get<uint32_t>()};
        };
        std::map<Key, const Json*> samples;
        for (const auto& old : reference.at("flows"))
            samples.emplace(key(old), &old);
        for (const auto& f : current.at("flows")) {
            auto match = samples.find(key(f));
            if (match == samples.end())
                continue;
            const auto& before = match->second->at("arrival_interval");
            const auto& after = f.at("arrival_interval");
            Json delta = nullptr;
            if (before.is_object() && after.is_object())
                delta = after.at("p50_us").get<double>() - before.at("p50_us").get<double>();
            rows.push_back({{"flow", f.at("id")},
                            {"interface", std::get<0>(key(f))},
                            {"link_generation", std::get<1>(key(f))},
                            {"median_interval_delta_us", delta}});
        }
    }
    return {{"same_deployment", comparable},
            {"current_session", current.at("capture_session")},
            {"reference_session", reference.at("capture_session")},
            {"matched_flows", rows},
            {"cross_session_clock_mapping", nullptr}};
}
} // namespace studio
