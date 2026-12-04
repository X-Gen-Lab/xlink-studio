#pragma once
#include <compare>
#include <cstdint>

namespace studio {
using InterfaceId = uint16_t;
using LinkId = uint16_t;

struct Address {
    uint16_t node{}, endpoint{};
    uint64_t generation{};
    uint16_t domain{};
    auto operator<=>(const Address&) const = default;
};

struct NodeIdentity {
    uint16_t domain{}, node{};
    uint64_t generation{};
    static NodeIdentity from(const Address& a) {
        return {a.domain, a.node, a.generation};
    }
    auto operator<=>(const NodeIdentity&) const = default;
};

struct IngressIdentity {
    InterfaceId interface{};
    uint64_t link_generation{};
    auto operator<=>(const IngressIdentity&) const = default;
};

struct ChannelIdentity {
    IngressIdentity ingress;
    uint32_t can_id{};
    uint64_t mapping_generation{};
};

struct RecordRef {
    uint64_t record{};
    IngressIdentity ingress;
};
} // namespace studio
