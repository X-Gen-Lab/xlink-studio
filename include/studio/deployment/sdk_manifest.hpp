#pragma once
#include "studio/host.hpp"

namespace studio {
// The official generation result, independent of any working directory or
// device state. The projection covers a subset of the declared deployment.
struct SdkDeployment {
    Json manifest, resources;
    std::optional<Json> projection;

    static bool recognizes(const Json&);
    static SdkDeployment load(const Path& manifest_path, Json manifest);
    Json report() const;
    Deployment project() const;
};
} // namespace studio
