#include "studio/runtime/capability.hpp"

namespace studio {
Json CapabilityStatus::json() const {
    const char* names[] = {"observe",     "raw_transmit",    "sample_publish",   "event_submit",
                           "rpc_call",    "stream_transfer", "routed_operation", "group_publish",
                           "clock_query", "security_query"};
    return {
        {"kind", names[static_cast<unsigned>(kind)]},
        {"availability", availability == CapabilityAvailability::Authorized     ? "authorized"
                         : availability == CapabilityAvailability::Configurable ? "configurable"
                                                                                : "unavailable"},
        {"origin", evidence == CapabilityEvidence::LocalRuntime ? "local_runtime" : "deployment"},
        {"interface", interface ? Json(interface) : Json(nullptr)},
        {"binding", binding ? Json(binding) : Json(nullptr)},
        {"reason", reason}};
}
} // namespace studio
