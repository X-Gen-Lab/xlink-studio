#include "studio/analysis/signals.hpp"
namespace studio {
void SignalStore::gap(InterfaceId id) {
    for (auto& [key, t] : tracks_)
        if (!id || key.interface == id)
            t.gap = true;
}
void SignalStore::append(const Observation& o) {
    auto id = o.raw.ingress.interface;
    if ((o.raw.flags & Gap) || o.state == "gap") {
        gap(id);
        return;
    }
    if (o.state != "decoded" || !o.detail.contains("fields") || !o.detail.contains("flow"))
        return;
    for (const auto& f : o.detail.at("fields")) {
        if (order_.size() == capacity_) {
            auto it = tracks_.find(order_.front());
            it->second.samples.pop_front();
            order_.pop_front();
            if (it->second.samples.empty())
                tracks_.erase(it);
        }
        SignalKey key{id ? id : InterfaceId(1), o.detail.at("flow").get<uint32_t>(),
                      f.at("name").get<std::string>()};
        auto& track = tracks_[key];
        track.unit = f.value("unit", "");
        track.samples.push_back({o.raw.us, f.at("value").get<double>(), track.gap});
        track.gap = false;
        order_.push_back(std::move(key));
    }
}
std::vector<SignalSample> SignalStore::recent(const SignalKey& k, uint64_t span,
                                              size_t limit) const {
    auto it = tracks_.find(k);
    if (it == tracks_.end() || !limit)
        return {};
    const auto& q = it->second.samples;
    auto end = q.back().us;
    auto min = end > span ? end - span : 0;
    auto start = std::lower_bound(q.begin() + (q.size() > limit ? q.size() - limit : 0), q.end(),
                                  min, [](auto s, uint64_t v) { return s.us < v; });
    return {start, q.end()};
}
std::string SignalStore::unit(const SignalKey& k) const {
    auto it = tracks_.find(k);
    return it == tracks_.end() ? std::string() : it->second.unit;
}
} // namespace studio
