#pragma once
#include "studio/host.hpp"

namespace studio {
enum class CapabilityKind {
    Observe,
    RawTransmit,
    SamplePublish,
    EventSubmit,
    RpcCall,
    StreamTransfer,
    RoutedOperation,
    GroupPublish,
    ClockQuery,
    SecurityQuery
};
enum class CapabilityAvailability { Unavailable, Configurable, Authorized };
enum class CapabilityEvidence { Deployment, LocalRuntime };
struct CapabilityStatus {
    CapabilityKind kind;
    CapabilityAvailability availability;
    CapabilityEvidence evidence;
    const char* reason;
    InterfaceId interface{};
    uint32_t binding{};
    Json json() const;
};
} // namespace studio
