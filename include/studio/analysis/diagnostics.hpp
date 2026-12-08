#pragma once
#include "studio/host.hpp"
#include <deque>
#include <map>

namespace studio {
// Physical utilization requires a driver or an independent instrument.
// A declared channel cost can estimate occupancy in a capture-local time window.
class LinkTraffic {
    struct Window {
        uint64_t first{}, last{}, frames{}, bytes{}, gaps{}, regressions{}, costed{};
        double cost_us{};
    };
    std::map<IngressIdentity, Window> links_;
    uint64_t untracked_{};
    struct Cost {
        uint32_t us;
        uint64_t generation;
        bool fd;
    };
    std::map<std::pair<InterfaceId, uint32_t>, Cost> costs_;

  public:
    explicit LinkTraffic(const Deployment&);
    void add(const Frame&);
    Json report() const;
};
Json observed_flow_intervals(const std::vector<std::shared_ptr<const Observation>>& rows,
                             const Deployment&);
Json compare_diagnostics(const Json& current, const Json& reference);
} // namespace studio
