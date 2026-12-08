#pragma once
#include "studio/host.hpp"

namespace studio {
struct ObjectDescriptor {
    std::string type, sha256;
    uint32_t size{};
    Json json() const;
    static ObjectDescriptor parse(const Json&);
};
// This callback is the product trust boundary. It runs on the calling thread before the owner
// admits the transfer. The bundled provider queries a trusted receiver-owned SQLite manifest.
using CheckpointQuery = std::function<Json()>;
struct TransferRequest {
    ObjectDescriptor object;
    Path source_file, manifest;
    std::string authorization_reference;
    std::optional<uint64_t> incoming_stream;
    CheckpointQuery recovery;
    bool start_paused{};
};
struct TransferSnapshot {
    uint64_t transfer{}, stream{}, session{};
    uint32_t service{}, total{}, source_read{}, locally_queued{}, accepted{}, credit{}, max_block{};
    std::optional<uint32_t> peer_confirmed, durable;
    std::optional<RecordRef> feedback_record;
    bool incoming{}, paused{}, verified{}, fin_ack{};
    std::string state, error;
    uint64_t started_us{}, progress_us{};
    uint32_t resume_offset{};
    Json json() const;
};
Json inspect_transfer_manifest(const Path&);
Json query_receiver_checkpoint(const Path&);
void export_verified_object(const Path& manifest, const Path& destination);
ObjectDescriptor describe_object(const Path&, const std::string& type);
} // namespace studio
