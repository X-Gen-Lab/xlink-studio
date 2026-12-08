#pragma once
#include "studio/host.hpp"
#include <stdexcept>
#include <xlink/bindings/can/endpoint.h>
#include <xlink/codec/compact.h>
#include <xlink/xlink.h>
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
    xlink_t runtime{};
    xlink_config_t runtime_config{};
    uint64_t generations[2]{};
    uint32_t sequence{};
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
         xlink_kernel_receive_fn receive, void* context, xlink_messaging_send_fn send = nullptr)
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
        contract.timed = send != nullptr;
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
        generations[0] = publisher ? f.source.generation : f.destination.generation;
        generations[1] = publisher ? f.destination.generation : f.source.generation;
        runtime_config.kernel = &config;
        runtime_config.node_generations = generations;
        runtime_config.sample_sequences = &sequence;
        runtime_config.send_sample = send;
        runtime_config.send_context = context;
        checked(xlink_init(&runtime, &runtime_config), "initialize SDK runtime");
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
        if (send)
            return; // Native publication sends a Canonical view straight to the CAN binding.
        auto status = xlink_transport_endpoint_init(&endpoint, &runtime.kernel, binding.interface,
                                                    &mapping, 1);
        if (status != XLINK_OK) {
            xlink_deinit(&runtime);
            checked(status, "initialize endpoint");
        }
    }
    ~Peer() {
        xlink_deinit(&runtime);
    }
};
} // namespace studio
