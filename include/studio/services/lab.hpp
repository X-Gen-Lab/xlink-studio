#pragma once
#include "studio/host.hpp"
namespace studio {
// Runs a bounded declarative scenario on isolated SDK nodes and records each invocation separately.
Json execute_lab(const Deployment&, const Json& plan, const Path& new_directory);
} // namespace studio
