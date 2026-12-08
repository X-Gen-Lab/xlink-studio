#pragma once
#include "studio/providers.hpp"
#include "studio/runtime/capability.hpp"
#include <algorithm>

namespace studio {
inline CapabilityStatus configure_send(CapabilityKind kind, const ProviderCapabilities& provider,
                                       const Deployment& project, InterfaceId interface) {
    using Availability = CapabilityAvailability;
    auto report = [&](Availability value, const char* reason) {
        return CapabilityStatus{kind, value, CapabilityEvidence::Deployment, reason, interface};
    };
    if (!provider.raw_send)
        return report(Availability::Unavailable, "This provider supports read-only input.");
    if (kind != CapabilityKind::RawTransmit && kind != CapabilityKind::SamplePublish)
        return report(Availability::Unavailable, "Select the corresponding service contract.");
    if (kind == CapabilityKind::SamplePublish &&
        std::none_of(project.bindings.begin(), project.bindings.end(), [&](const auto& b) {
            return b.interface == interface && project.flow(b.flow).kind == "SAMPLE";
        }))
        return report(Availability::Unavailable, "No SAMPLE binding on this interface.");
    return report(Availability::Configurable, "Requires a scoped Participant connection.");
}

inline const char* send_constraint(const std::vector<CapabilityStatus>& grants, CapabilityKind kind,
                                   InterfaceId interface, bool writable, bool publication_pending) {
    if (!writable)
        return "The selected session is read-only.";
    if (kind == CapabilityKind::SamplePublish && publication_pending)
        return "A publication is already in progress.";
    for (const auto& grant : grants)
        if (grant.kind == kind && grant.interface == interface &&
            grant.availability == CapabilityAvailability::Authorized)
            return nullptr;
    return "Requires a scoped Participant connection.";
}
} // namespace studio
