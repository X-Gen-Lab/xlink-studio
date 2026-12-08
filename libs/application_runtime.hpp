#pragma once
#include "studio/domain/identity.hpp"
#include <xlink/xlink.h>

namespace studio {
// Storage is owned by the protocol executor. The SDK retains its address
// and the component descriptors until deinit returns XLINK_OK.
struct ApplicationRuntime {
    xlink_t value{};
    xlink_kernel_node_t node{};
    xlink_kernel_config_t kernel{};
    xlink_config_t config{};
    xlink_runtime_delivery_t delivery{};
    xlink_runtime_reliable_t reliable{};
    xlink_runtime_stream_t stream{};
    uint64_t generation{};

    ApplicationRuntime() = default;
    ApplicationRuntime(const ApplicationRuntime&) = delete;

    void configure(NodeIdentity id, xlink_kernel_clock_fn now, void* context) {
        node.id = id.node;
        generation = id.generation;
        kernel.domain = id.domain;
        kernel.nodes = &node;
        kernel.node_count = 1;
        kernel.now = now;
        kernel.clock_context = context;
        config.kernel = &kernel;
        config.node_generations = &generation;
    }
    xlink_status_t openDelivery(xlink_delivery_t& state, const xlink_delivery_config_t& definition,
                                uint32_t service, bool incoming) {
        delivery = {&state, &definition};
        config.deliveries = &delivery;
        config.delivery_count = 1;
        reliable = {service, 0, 0};
        config.reliable = &reliable;
        config.reliable_count = incoming ? 0 : 1;
        return xlink_init(&value, &config);
    }
    xlink_status_t openStream(xlink_stream_t& state, const xlink_stream_config_t& definition,
                              uint32_t service) {
        stream = {&state, &definition, service};
        config.streams = &stream;
        config.stream_count = 1;
        return xlink_init(&value, &config);
    }
};
} // namespace studio
