#include "peer.hpp"
#include <algorithm>
#include <map>
#include <xlink/bindings/can/frame.h>
#include <xlink/codec/canonical.h>
#include <xlink/codec/compact.h>
#include <xlink/transport/rx.h>
namespace studio {
namespace {
struct Span {
    uint16_t start, size;
    uint64_t record;
    uint8_t physical;
};
struct Decoder {
    Peer peer;
    xlink_transport_rx_t rx{};
    xlink_transport_rx_slot_t slot{};
    xlink_transport_rx_config_t config{};
    Bytes buffer;
    bool bound{};
    std::map<uint16_t, Span> spans;
    Observation* output{};
    unsigned payload_offset{};
    uint16_t evidence_record_size{};
    Decoder(const Flow& f, const Schema& s, uint16_t domain)
        : peer(f, s, domain, false, receive, this), buffer(peer.lane.max_record) {
        slot.data = buffer.data();
        slot.capacity = uint16_t(buffer.size());
        config = {&peer.lane, &slot, accept, this, 1, 1, 1};
        checked(xlink_transport_rx_init(&rx, &config), "initialize analysis receiver");
    }
    ~Decoder() {
        if (bound)
            xlink_transport_rx_close(&rx, peer.flow.can, peer.flow.generation);
        xlink_transport_rx_deinit(&rx);
    }
    static xlink_status_t accept(void* p, const xlink_transport_rx_record_t* r) {
        auto& d = *static_cast<Decoder*>(p);
        // Borrowed codec views expire on return. Retain only the byte offset
        // needed to connect kernel delivery with the original CAN frames.
        if (d.peer.lane.mode == XLINK_TRANSPORT_COMPACT) {
            d.payload_offset = XLINK_COMPACT_RECORD_SIZE - XLINK_COMPACT_PAYLOAD_SIZE;
        } else {
            xlink_canonical_record_t record{};
            auto rc = xlink_canonical_decode(r->data, r->size, &record);
            if (rc != XLINK_OK)
                return rc;
            d.payload_offset = record.payload - r->data;
        }
        return xlink_transport_endpoint_accept(&d.peer.endpoint, r);
    }
    static void receive(void* ctx, const xlink_kernel_flow_t*, const xlink_kernel_message_t* m) {
        auto& d = *static_cast<Decoder*>(ctx);
        auto& out = *d.output;
        auto& j = out.detail;
        out.state = "decoded";
        j["sequence"] = m->sequence;
        j["source_time_us"] = nullptr;
        if (m->rpc) {
            j["message_id"] = m->rpc->message_id;
            j["transaction_id"] = m->rpc->transaction_id;
            j["requester_generation"] = m->rpc->requester_generation;
        }
        j["schema"] = d.peer.schema.name;
        j["schema_sha256"] = d.peer.schema.digest;
        j["fields"] = Json::array();
        j["source_records"] = Json::array();
        for (auto& [offset, ref] : d.spans)
            j["source_records"].push_back(ref.record);
        for (auto& f : d.peer.schema.fields) {
            unsigned n = f.type == "u8" ? 1 : f.type == "u16" || f.type == "i16" ? 2 : 4;
            uint32_t raw{};
            for (unsigned i = 0; i < n; i++)
                raw |= uint32_t(m->data[f.offset + i]) << (8 * i);
            int64_t value = raw;
            if (f.type[0] == 'i' && (raw & (uint32_t(1) << (8 * n - 1))))
                value -= int64_t(1) << (8 * n);
            Json refs = Json::array();
            const unsigned begin = d.payload_offset + f.offset, end = begin + n;
            for (auto& [offset, r] : d.spans) {
                auto first = std::max<unsigned>(begin, offset),
                     last = std::min<unsigned>(end, offset + r.size);
                if (first < last)
                    refs.push_back({{"record", r.record},
                                    {"offset", r.physical + first - offset},
                                    {"length", last - first}});
            }
            j["fields"].push_back({{"name", f.name},
                                   {"raw", value},
                                   {"value", value * f.scale},
                                   {"unit", f.unit},
                                   {"bytes", refs}});
        }
    }
    void feed(Observation& o) {
        auto& f = o.raw;
        auto& mapping = peer.flow;
        o.detail = {
            {"flow", mapping.id},
            {"kind", mapping.kind},
            {"source_node", mapping.source.node},
            {"source_generation", mapping.source.generation},
            {"destination_node", mapping.destination.node},
            {"destination_generation", mapping.destination.generation},
            {"identity_basis", mapping.mode == "compact" ? "deployment" : "wire + deployment"}};
        if (!bound) {
            // The observer owns a new isolated analysis context, with no old local buffers.
            xlink_transport_barrier_t barrier{0, true, true, true};
            checked(xlink_transport_rx_bind(&rx, f.can, mapping.generation, &barrier, f.us),
                    "bind analysis receiver");
            bound = true;
        }
        peer.now = f.us;
        output = &o;
        xlink_transport_frame_t input{
            f.can, f.data.data(), f.size,
            uint8_t(XLINK_TRANSPORT_EXTENDED | ((f.flags & FD) ? XLINK_TRANSPORT_FD : 0))};
        bool consumed{};
        auto rc = xlink_transport_rx_feed(&rx, &input, f.us, &consumed);
        if (rc == XLINK_OK) {
            // Only frames accepted by SDK RX contribute evidence. Kernel delivery
            // occurs in step() below, after their references are available.
            if (peer.lane.mode == XLINK_TRANSPORT_COMPACT) {
                spans.clear();
                spans.emplace(0, Span{0, f.size, f.id, 0});
            } else {
                xlink_transport_segment_t seg{};
                checked(xlink_transport_segment_decode(xlink_transport_mtu(peer.lane.mode),
                                                       f.data.data(), f.size, evidence_record_size,
                                                       &seg),
                        "locate accepted segment");
                if (seg.first) {
                    spans.clear();
                    evidence_record_size = seg.total;
                }
                spans.emplace(seg.offset,
                              Span{seg.offset, seg.size, f.id, XLINK_TRANSPORT_SEGMENT_HEADER});
            }
            o.state = "segment";
            size_t worked{};
            checked(xlink_kernel_step(&peer.kernel, 1, &worked), "step analysis kernel");
        } else {
            o.state = status_name(rc);
        }
        output = nullptr;
    }
};
} // namespace
struct Engine::State {
    Deployment deployment;
    std::map<uint32_t, std::unique_ptr<Decoder>> lanes;
    uint64_t now{};
    explicit State(Deployment d) : deployment(std::move(d)) {
        reset();
    }
    void reset() {
        lanes.clear();
        for (auto& f : deployment.flows)
            if (auto s = deployment.schema(f))
                lanes.emplace(f.can, std::make_unique<Decoder>(f, *s, deployment.domain));
    }
};
Engine::Engine(Deployment d) : state_(std::make_unique<State>(std::move(d))) {}
Engine::~Engine() = default;
const Deployment& Engine::deployment() const {
    return state_->deployment;
}
std::vector<Observation> Engine::advance(uint64_t now) {
    if (now < state_->now)
        throw std::invalid_argument("non-monotonic clock");
    state_->now = now;
    std::vector<Observation> events;
    for (auto& [can, d] : state_->lanes) {
        uint32_t id;
        uint64_t wake;
        if (xlink_transport_rx_next(&d->rx, now, &id, &wake) && wake <= now) {
            auto rc = xlink_transport_rx_service(&d->rx, can, now);
            if (rc == XLINK_TIMEOUT) {
                Frame f;
                f.flags = Tick;
                f.us = now;
                f.can = can;
                Observation event{f, "timeout"};
                event.detail["source_records"] = Json::array();
                for (auto& [off, ref] : d->spans)
                    event.detail["source_records"].push_back(ref.record);
                events.push_back(std::move(event));
                d->spans.clear();
            }
        }
    }
    return events;
}
Observation Engine::ingest(const Frame& f) {
    if (f.size > 64 || f.us < state_->now)
        throw std::invalid_argument("invalid frame or time");
    state_->now = f.us;
    Observation o{f, "unmapped"};
    if (f.media.index()) {
        o.state = std::holds_alternative<Datagram>(f.media) ? "raw_datagram" : "raw_bytes";
        return o;
    }
    if (f.flags & Gap) {
        state_->reset();
        o.state = "capture_gap";
        return o;
    }
    if (f.flags & Tick) {
        o.state = "clock";
        return o;
    }
    if (f.flags & LocalTx) {
        o.state = "driver_accepted";
        return o;
    }
    if (!(f.flags & Extended) || f.flags & (RTR | Error)) {
        o.state = "raw";
        return o;
    }
    auto found = state_->lanes.find(f.can);
    if (found != state_->lanes.end()) {
        found->second->feed(o);
        return o;
    }
    for (auto& flow : deployment().flows)
        if (flow.can == f.can) {
            o.state = "unknown_schema";
            break;
        }
    return o;
}
} // namespace studio
