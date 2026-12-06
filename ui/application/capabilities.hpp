#pragma once
#include "studio/providers.hpp"
#include "studio/runtime/session.hpp"
#include <algorithm>

namespace ui {
enum class SendCapability { Raw, Sample };
enum class Availability { Unavailable, Configurable, Authorized };

struct Capability {
    Availability availability;
    const char* reason;
};

// A configurable operation still needs an identity-scoped grant from the Host.
class CapabilityRegistry {
  public:
    static Capability configure(SendCapability kind, const studio::ProviderCapabilities& provider,
                                const studio::Deployment& project, studio::InterfaceId interface) {
        if (!provider.raw_send)
            return {Availability::Unavailable, "This provider supports read-only input."};
        if (kind == SendCapability::Sample &&
            std::none_of(project.bindings.begin(), project.bindings.end(), [&](const auto& b) {
                return b.interface == interface && project.flow(b.flow).kind == "SAMPLE";
            }))
            return {Availability::Unavailable, "No SAMPLE binding on this interface."};
        return {Availability::Configurable, "Requires a scoped Participant connection."};
    }
    static Capability active(SendCapability kind, bool writableContext, studio::SessionId session,
                             std::optional<uint32_t> sampleFlow, bool publicationPending) {
        if (!writableContext)
            return {Availability::Unavailable, "The selected session is read-only."};
        if (!session || ((kind == SendCapability::Sample) != sampleFlow.has_value()))
            return {Availability::Unavailable, "Requires a scoped Participant connection."};
        if (kind == SendCapability::Sample && publicationPending)
            return {Availability::Unavailable, "A publication is already in progress."};
        return {Availability::Authorized, "Local session grant. The Host checks each submission."};
    }
};
} // namespace ui
