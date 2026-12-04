#include "peer.hpp"
#include <map>
#include <random>
#include <xlink/bindings/can/frame.h>
#include <xlink/codec/compact.h>
namespace studio {
void simulate(const Deployment& d, const Simulation& settings, const EmitFrame& emit) {
    if (d.bindings.empty())
        throw std::invalid_argument("simulation needs a declared flow");
    if (settings.fault != "none" && settings.fault != "drop-last" &&
        settings.fault != "duplicate" && settings.fault != "corrupt" && settings.fault != "delay")
        throw std::invalid_argument("unknown fault");
    if (!settings.period_us)
        throw std::invalid_argument("period must be positive");
    struct Source {
        std::unique_ptr<Peer> peer;
        Bytes* payload;
        IngressIdentity ingress;
        bool producer;
        Bytes encoded;
    };
    std::map<uint32_t, Bytes> payloads;
    std::vector<Source> sources;
    for (const auto& binding : d.bindings) {
        const auto& flow = d.flow(binding.flow);
        auto schema = d.schema(flow);
        if (!schema)
            throw std::invalid_argument("simulation needs each declared schema");
        auto [entry, first] = payloads.try_emplace(flow.id, schema->size);
        auto peer = std::make_unique<Peer>(flow, *schema, binding, true, nullptr, nullptr);
        Bytes encoded(peer->lane.max_record);
        auto ingress = d.legacy_input ? IngressIdentity{} : d.ingress(binding.interface);
        sources.push_back({std::move(peer), &entry->second, ingress, first, std::move(encoded)});
    }
    std::mt19937 random(settings.seed);
    uint64_t clock{};
    for (uint32_t i = 0; i < settings.count; i++) {
        auto released = clock;
        for (auto& instance : sources) {
            auto& source = *instance.peer;
            const auto& f = source.flow;
            const auto& binding = source.binding;
            auto schema = &source.schema;
            auto& payload = *instance.payload;
            if (instance.producer) {
                if (schema->id == XLINK_COMPACT_VELOCITY_I16_SCHEMA &&
                    payload.size() == XLINK_COMPACT_PAYLOAD_SIZE) {
                    int16_t linear = i ? int16_t(int(random() % 1100) - 550) : -123,
                            angular = i ? int16_t(int(random() % 90) - 45) : 45;
                    payload = {uint8_t(linear), uint8_t(uint16_t(linear) >> 8), uint8_t(angular),
                               uint8_t(uint16_t(angular) >> 8)};
                } else {
                    for (auto& b : payload)
                        b = uint8_t(random());
                }
            }
            xlink_kernel_message_t m{};
            m.source_generation = f.source.generation;
            m.target_generation = f.destination.generation;
            m.data = payload.data();
            m.size = uint16_t(payload.size());
            m.sequence = 0x01020304U + i;
            xlink_kernel_rpc_t rpc{};
            if (f.kind != "SAMPLE") {
                m.sequence = 0;
                rpc.message_id = i + 1;
                rpc.transaction_id = i + 1;
                rpc.requester_generation =
                    f.kind == "REQUEST" ? f.source.generation : f.destination.generation;
                m.rpc = &rpc;
            }
            auto& encoded = instance.encoded;
            uint16_t n{};
            checked(xlink_transport_endpoint_encode(&source.endpoint, binding.can,
                                                    binding.generation, &m, 0, clock,
                                                    encoded.data(), encoded.size(), &n),
                    "encode simulated message");
            if (settings.fault == "corrupt")
                encoded[n - 1] ^= 1;
            uint16_t offset{}, next{};
            do {
                Frame raw;
                raw.us = clock;
                raw.can = binding.can;
                raw.ingress = instance.ingress;
                if (binding.mode == "compact") {
                    raw.size = XLINK_COMPACT_RECORD_SIZE;
                    std::copy_n(encoded.begin(), raw.size, raw.data.begin());
                    next = n;
                } else {
                    if (binding.mode == "fd")
                        raw.flags |= FD;
                    checked(xlink_transport_segment_encode(
                                xlink_transport_mtu(source.lane.mode), uint8_t(i), encoded.data(),
                                n, offset, raw.data.data(), raw.data.size(), &raw.size, &next),
                            "segment simulated record");
                }
                raw.dlc = dlc_for_size(raw.size);
                if (settings.fault != "drop-last" || next != n) {
                    if (!emit(raw))
                        return;
                    if (settings.fault == "duplicate" && !emit(raw))
                        return;
                }
                offset = next;
                clock += settings.fault == "delay" ? 100001 : 1;
            } while (offset < n);
        }
        clock = std::max(clock, released + settings.period_us);
    }
    Frame tick;
    tick.us = clock + 100000;
    tick.flags = Tick;
    emit(tick);
}
} // namespace studio
