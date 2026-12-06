#pragma once
#include "studio/host.hpp"
#include <map>
#include <set>

namespace studio {
using StationId = std::pair<uint16_t, uint16_t>;
struct NetworkStation {
    StationId id;
    uint64_t generation{};
    std::string device, runtime;
    std::set<InterfaceId> interfaces;
    std::set<uint16_t> endpoints;
};
struct NetworkChannel {
    uint16_t id{}, interface{}, max_record{};
    StationId a, b;
    uint32_t ab{}, ba{}, frame_us{}, queue_us{}, process_us{}, period_us{}, silence_us{};
    uint64_t generation{}, link_generation{};
    bool fd{}, shared_bus{};
    StationId other(StationId) const;
};
struct NetworkRpc {
    uint16_t id{};
    std::string name;
    Address source, target;
    std::pair<uint16_t, uint16_t> request_schema, response_schema;
    uint16_t request_size{}, response_size{};
    std::vector<uint16_t> forward, feedback;
    uint32_t deadline_us{}, handler_us{}, lease_us{};
    uint8_t hop_limit{};
};
struct NetworkGroup {
    uint16_t id{}, address{}, endpoint{}, max_payload{};
    uint64_t generation{};
    Address source;
    uint8_t hop_limit{};
    std::vector<uint16_t> tree;
    std::set<StationId> subscribers;
};
struct ProxyRule {
    uint16_t upstream{}, downstream{};
    uint8_t rank{};
    uint32_t reply_reserve_us{}, downstream_us{};
    std::string authorization;
};
struct NetworkPlan {
    std::map<StationId, NetworkStation> stations;
    std::map<uint16_t, NetworkChannel> channels;
    std::map<uint16_t, NetworkRpc> calls;
    std::map<uint16_t, NetworkGroup> groups;
    std::vector<ProxyRule> proxies;
    uint8_t slots{}, seen{};
    uint32_t residence_us{};
    static std::shared_ptr<const NetworkPlan> compile(const Deployment&);
    Json path(uint16_t service) const;
    Json snapshot() const;
};
Json observed_network(const Path& capture, std::optional<uint64_t> through_us = {});
Json compare_networks(const Deployment&, const Deployment&);
} // namespace studio
