#pragma once
#include "studio/host.hpp"
namespace studio {
class TrafficQuery {
    struct Term {
        std::string field, op;
        Json value;
    };
    std::vector<Term> terms_;

  public:
    explicit TrafficQuery(std::string_view expression = {});
    bool matches(const Observation&, const Deployment&) const;
};
Json query_archive(const Path&, const TrafficQuery&, uint64_t after, uint32_t limit);
std::optional<Frame> archive_frame(const Path&, uint64_t record);
} // namespace studio
