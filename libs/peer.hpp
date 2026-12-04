#pragma once
#include "studio/host.hpp"
#include <stdexcept>
#include <xlink/codec/compact.h>
#include <xlink/runtime/endpoint.h>
#include <xlink/runtime/kernel.h>
namespace studio {
inline void checked(xlink_status_t result, const char* operation) {
    if (result != XLINK_OK)
        throw std::runtime_error(std::string(operation) + " / " + status_name(result));
}
// A private SDK endpoint interprets one declared path. Its bindings are local
// analysis state; creating it does not activate nodes on the physical network.
class Peer {
  public:
    const Flow& flow;
    const Schema& schema;
    const ChannelBinding& binding;
    xlink_kernel_t kernel{};
    xlink_kernel_node_t nodes[2]{};
    xlink_kernel_flow_t contract{};
    xlink_kernel_slot_t slot{};
    xlink_kernel_rpc_t rpc{};
    xlink_kernel_config_t config{};
    xlink_transport_rx_lane_t lane{};
    xlink_transport_map_t mapping{};
    xlink_transport_endpoint_t endpoint{};
    Bytes payload;
    uint64_t now{};
    Peer(const Peer&) = delete;
    Peer(const Flow& f, const Schema& s, const ChannelBinding& channel, bool publisher,
         xlink_kernel_receive_fn receive, void* context)
        : flow(f), schema(s), binding(channel), payload(s.size) {
        nodes[0].id = publisher ? f.source.node : f.destination.node;
        nodes[1].id = publisher ? f.destination.node : f.source.node;
        contract.id = f.id;
        contract.source = f.source.node;
        contract.destination = f.destination.node;
        contract.source_endpoint = f.source.endpoint;
        contract.destination_endpoint = f.destination.endpoint;
        contract.schema = s.id;
        contract.size = s.size;
        contract.kind = f.kind == "SAMPLE"    ? XLINK_KERNEL_SAMPLE
                        : f.kind == "REQUEST" ? XLINK_KERNEL_REQUEST
                                              : XLINK_KERNEL_RESPONSE;
        const bool sample = contract.kind == XLINK_KERNEL_SAMPLE;
        contract.window = sample ? 65535 : 0;
        contract.traffic_class = sample ? XLINK_KERNEL_REALTIME : XLINK_KERNEL_TRANSACTIONAL;
        contract.receive = receive;
        contract.context = context;
        if (!publisher) {
            slot.data = payload.data();
            slot.capacity = s.size;
            slot.rpc = sample ? nullptr : &rpc;
        }
        config.domain = f.source.domain;
        config.nodes = nodes;
        config.node_count = 2;
        config.flows = &contract;
        config.slots = &slot;
        config.flow_count = 1;
        config.peer_count = 1;
        config.now = [](void* p) { return static_cast<Peer*>(p)->now; };
        config.clock_context = this;
        checked(xlink_kernel_init(&kernel, &config), "initialize kernel");
        checked(xlink_kernel_bind(&kernel, f.source.node, f.source.generation), "bind source");
        checked(xlink_kernel_bind(&kernel, f.destination.node, f.destination.generation),
                "bind destination");
        lane.can_id = binding.can;
        lane.peer = nodes[1].id;
        lane.channel = 1;
        lane.mode = binding.mode == "compact" ? XLINK_TRANSPORT_COMPACT
                    : binding.mode == "fd"    ? XLINK_TRANSPORT_SEGMENT_FD
                                              : XLINK_TRANSPORT_SEGMENT_CLASSIC;
        lane.max_record = binding.mode == "compact" ? XLINK_COMPACT_RECORD_SIZE : s.size + 128;
        lane.lifetime_us = 100000;
        lane.silence_us = 1000000;
        lane.rate_hz = 100;
        lane.burst = 1;
        lane.window = binding.mode == "compact" ? contract.window : 127;
        mapping.lane = &lane;
        mapping.generation = binding.generation;
        mapping.source_generation = f.source.generation;
        mapping.target_generation = f.destination.generation;
        mapping.flow_id = f.id;
        mapping.requirements = XLINK_TRANSPORT_TRUSTED_LINK;
        checked(xlink_transport_endpoint_init(&endpoint, &kernel, binding.interface, &mapping, 1),
                "initialize endpoint");
    }
    ~Peer() {
        for (const auto& a : {flow.source, flow.destination}) {
            xlink_kernel_quiesce(&kernel, a.node, a.generation);
            size_t work{};
            xlink_kernel_step(&kernel, 8, &work);
            xlink_kernel_unbind(&kernel, a.node, a.generation);
        }
        xlink_kernel_deinit(&kernel);
    }
};
} // namespace studio
