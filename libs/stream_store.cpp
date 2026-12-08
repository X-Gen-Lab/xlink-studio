#include "stream_store.hpp"
#include <atomic>
#include <chrono>
#include <openssl/evp.h>
#include <sqlite3.h>

namespace studio {
namespace {
void require(bool ok, const char* msg) {
    if (!ok)
        throw std::runtime_error(msg);
}
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
struct Database {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
    Database(const Path& path, int flags) {
        require(!path.empty() && path != ":memory:", "a persistent stream manifest is required");
        sqlite3* raw{};
        auto name = path.u8string();
        auto rc =
            sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &raw, flags, nullptr);
        db.reset(raw);
        check(rc);
        sqlite3_busy_timeout(raw, 2500);
    }
    void check(int rc) {
        if (rc != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db.get()));
    }
    void exec(const char* sql) {
        check(sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr));
    }
    Statement statement(const char* sql) {
        sqlite3_stmt* s{};
        check(sqlite3_prepare_v2(db.get(), sql, -1, &s, nullptr));
        return {s, sqlite3_finalize};
    }
    Json meta() {
        auto s = statement("SELECT doc FROM transfer WHERE id=1");
        int rc = sqlite3_step(s.get());
        if (rc == SQLITE_DONE)
            return nullptr;
        require(rc == SQLITE_ROW, "cannot read stream manifest");
        return Json::parse(reinterpret_cast<const char*>(sqlite3_column_text(s.get(), 0)));
    }
    void put(const Json& meta) {
        auto s = statement("INSERT OR REPLACE INTO transfer(id,doc) VALUES(1,?)");
        auto text = meta.dump();
        check(sqlite3_bind_text(s.get(), 1, text.c_str(), -1, SQLITE_TRANSIENT));
        require(sqlite3_step(s.get()) == SQLITE_DONE, "stream manifest write failed");
    }
    void atomic(auto fn) {
        exec("BEGIN IMMEDIATE");
        try {
            fn();
            exec("COMMIT");
        } catch (...) {
            sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    }
};
struct Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    Hash() {
        require(ctx && EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) == 1,
                "SHA-256 init failed");
    }
    void update(const void* data, size_t size) {
        require(EVP_DigestUpdate(ctx.get(), data, size) == 1, "SHA-256 update failed");
    }
    std::string finish() {
        unsigned char out[EVP_MAX_MD_SIZE];
        unsigned len{};
        require(EVP_DigestFinal_ex(ctx.get(), out, &len) == 1, "SHA-256 finish failed");
        return hex(out, len);
    }
};
uint32_t file_size32(const Path& p) {
    require(std::filesystem::is_regular_file(p), "source must be a regular file");
    auto size = std::filesystem::file_size(p);
    require(size <= UINT32_MAX, "single stream exceeds uint32 length");
    return uint32_t(size);
}
std::string hash_prefix(std::ifstream& file, uint32_t count) {
    Hash hash;
    std::array<char, 65536> buffer;
    file.clear();
    file.seekg(0);
    while (count) {
        auto n = std::min<size_t>(buffer.size(), count);
        file.read(buffer.data(), n);
        require(size_t(file.gcount()) == n, "source changed or read failed");
        hash.update(buffer.data(), n);
        count -= n;
    }
    return hash.finish();
}
std::string scan_blocks(Database& db, uint32_t total, std::ostream* output = nullptr) {
    auto s = db.statement("SELECT offset,bytes FROM blocks ORDER BY offset");
    Hash hash;
    uint32_t next{};
    int rc;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) {
        auto n = sqlite3_column_bytes(s.get(), 1);
        require(sqlite3_column_int64(s.get(), 0) == next && n > 0 && unsigned(n) <= total - next,
                "invalid stored object prefix");
        auto* b = sqlite3_column_blob(s.get(), 1);
        hash.update(b, n);
        if (output) {
            output->write(reinterpret_cast<const char*>(b), n);
            require(bool(*output), "object export failed");
        }
        next += n;
    }
    require(rc == SQLITE_DONE && next == total, "incomplete stored object prefix");
    return hash.finish();
}
void check_recovery(const Json& old, const Json& fresh, const Json& proof) {
    require(proof.at("role") == "receiver" && !old.is_null(),
            "receiver checkpoint evidence required");
    for (auto key : {"object", "authorization_reference", "source", "target", "protocol_stream_id",
                     "deployment_digest", "service"})
        require(old.at(key) == proof.at(key), "checkpoint does not match the previous transfer");
    for (auto key : {"object", "authorization_reference", "service"})
        require(old.at(key) == fresh.at(key), "object or authorization changed");
    bool changed = false;
    for (auto key : {"source", "target"}) {
        auto& a = old.at(key);
        auto& b = fresh.at(key);
        require(a.size() == 4 && b.size() == 4 && a[0] == b[0] && a[1] == b[1] && a[2] == b[2] &&
                    b[3] >= a[3],
                "peer identity mismatch");
        changed |= b[3] > a[3];
    }
    require(changed && old.at("protocol_stream_id") != fresh.at("protocol_stream_id") &&
                old.at("role") == fresh.at("role"),
            "recovery requires fresh generation and stream identity");
}
uint32_t bounded_size(const Json& j) {
    require(j.is_number_unsigned() && j.get<uint64_t>() <= UINT32_MAX,
            "invalid uint32 object length or offset");
    return j.get<uint32_t>();
}
} // namespace
Json ObjectDescriptor::json() const {
    return {{"type", type}, {"size", size}, {"sha256", sha256}};
}
ObjectDescriptor ObjectDescriptor::parse(const Json& j) {
    ObjectDescriptor o{j.at("type"), j.at("sha256"), bounded_size(j.at("size"))};
    require(!o.type.empty() && o.type.size() <= 128 && o.sha256.size() == 64 &&
                o.sha256.find_first_not_of("0123456789abcdef") == std::string::npos,
            "invalid object descriptor");
    return o;
}
ObjectDescriptor describe_object(const Path& p, const std::string& type) {
    auto size = file_size32(p);
    std::ifstream file(p, std::ios::binary);
    require(bool(file), "cannot open source");
    return ObjectDescriptor::parse(ObjectDescriptor{type, hash_prefix(file, size), size}.json());
}
struct StreamStore::Data {
    std::unique_ptr<Database> db;
    std::ifstream input;
    Json meta;
    void update(auto fn) {
        db->atomic([&] {
            auto current = db->meta();
            for (auto key : {"protocol_stream_id", "source", "target", "role"})
                require(current.at(key) == meta.at(key), "stream writer superseded");
            fn();
            db->put(meta);
        });
    }
};
StreamStore::StreamStore() : data_(std::make_unique<Data>()) {}
StreamStore::~StreamStore() = default;
uint32_t StreamStore::prepare(const TransferRequest& req, Json manifest) {
    auto& d = *data_;
    auto proof = req.recovery ? req.recovery() : Json(nullptr);
    uint32_t offset = proof.is_null() ? 0 : bounded_size(proof.at("last_durable_offset"));
    require(offset <= req.object.size, "checkpoint exceeds object size");
    const bool receiver = req.incoming_stream.has_value();
    if (!receiver) {
        require(file_size32(req.source_file) == req.object.size,
                "source length differs from descriptor");
        d.input.open(req.source_file, std::ios::binary);
        require(bool(d.input), "cannot open source file");
        require(hash_prefix(d.input, req.object.size) == req.object.sha256,
                "source SHA-256 mismatch");
        if (!proof.is_null())
            require(hash_prefix(d.input, offset) == proof.at("prefix_sha256").get<std::string>(),
                    "source differs at durable checkpoint");
    }
    if (!req.manifest.parent_path().empty())
        std::filesystem::create_directories(req.manifest.parent_path());
    if (proof.is_null())
        require(!std::filesystem::exists(req.manifest),
                "fresh stream requires a new manifest file");
    d.db = std::make_unique<Database>(req.manifest, SQLITE_OPEN_READWRITE |
                                                        (proof.is_null() ? SQLITE_OPEN_CREATE : 0));
    d.db->exec("PRAGMA synchronous=FULL");
    d.db->atomic([&] {
        if (proof.is_null()) {
            auto tables = d.db->statement("SELECT count(*) FROM sqlite_master");
            require(sqlite3_step(tables.get()) == SQLITE_ROW &&
                        sqlite3_column_int(tables.get(), 0) == 0,
                    "stream manifest already in use");
        }
        d.db->exec("CREATE TABLE IF NOT EXISTS transfer(id INTEGER PRIMARY KEY CHECK(id=1),doc "
                   "TEXT NOT NULL)");
        d.db->exec(
            "CREATE TABLE IF NOT EXISTS blocks(offset INTEGER PRIMARY KEY,bytes BLOB NOT NULL)");
        auto old = d.db->meta();
        if (proof.is_null())
            require(old.is_null(), "manifest already belongs to a transfer");
        else {
            check_recovery(old, manifest, proof);
            manifest["resume_evidence"] = {{"protocol_stream_id", proof.at("protocol_stream_id")},
                                           {"source", proof.at("source")},
                                           {"target", proof.at("target")},
                                           {"deployment_digest", proof.at("deployment_digest")},
                                           {"durable_offset", offset},
                                           {"prefix_sha256", proof.at("prefix_sha256")}};
            if (receiver)
                require(old.at("last_durable_offset") == offset &&
                            scan_blocks(*d.db, offset) ==
                                proof.at("prefix_sha256").get<std::string>(),
                        "receiver checkpoint changed");
        }
        manifest["last_confirmed_offset"] = nullptr;
        manifest["last_durable_offset"] =
            receiver ? Json(offset) : (proof.is_null() ? Json(nullptr) : Json(offset));
        manifest["resume_offset"] = offset;
        manifest["state"] = "assembled";
        d.db->put(manifest);
    });
    d.meta = std::move(manifest);
    return offset;
}
Bytes StreamStore::read(uint32_t offset, uint16_t count) {
    auto& d = *data_;
    progress(offset, "active");
    Bytes bytes(count);
    d.input.clear();
    d.input.seekg(offset);
    d.input.read(reinterpret_cast<char*>(bytes.data()), count);
    require(d.input.gcount() == count, "object read failed");
    return bytes;
}
void StreamStore::append(uint32_t offset, const Bytes& bytes) {
    auto& d = *data_;
    d.update([&] {
        require(d.meta.at("last_durable_offset") == offset, "noncontiguous checkpoint");
        auto s = d.db->statement("INSERT INTO blocks(offset,bytes) VALUES(?,?)");
        d.db->check(sqlite3_bind_int64(s.get(), 1, offset));
        d.db->check(
            sqlite3_bind_blob(s.get(), 2, bytes.data(), int(bytes.size()), SQLITE_TRANSIENT));
        require(sqlite3_step(s.get()) == SQLITE_DONE, "staging object block failed");
        d.meta["last_durable_offset"] = uint64_t(offset) + bytes.size();
        d.meta["state"] = "receiving";
    });
}
void StreamStore::verify() {
    auto& d = *data_;
    d.update([&] {
        auto o = ObjectDescriptor::parse(d.meta.at("object"));
        require(d.meta.at("last_durable_offset") == o.size &&
                    scan_blocks(*d.db, o.size) == o.sha256,
                "stored object SHA-256 mismatch");
        d.meta["state"] = "verified";
    });
}
void StreamStore::progress(std::optional<uint32_t> prefix, std::string state) {
    auto& d = *data_;
    d.update([&] {
        if (d.meta.at("role") == "sender") {
            d.meta["last_confirmed_offset"] = prefix ? Json(*prefix) : Json(nullptr);
            d.meta["state"] = state;
        } else if (d.meta.at("state") != "verified")
            d.meta["state"] = state;
        d.meta["local_outcome"] = state;
    });
}
Json inspect_transfer_manifest(const Path& p) {
    Database db(p, SQLITE_OPEN_READONLY);
    return db.meta();
}
Json query_receiver_checkpoint(const Path& p) {
    Database db(p, SQLITE_OPEN_READONLY);
    db.exec("BEGIN");
    auto m = db.meta();
    require(m.at("role") == "receiver", "trusted receiver manifest required");
    m["prefix_sha256"] = scan_blocks(db, bounded_size(m.at("last_durable_offset")));
    return m;
}
void export_verified_object(const Path& manifest, const Path& destination) {
    Database db(manifest, SQLITE_OPEN_READONLY);
    db.exec("BEGIN");
    auto m = db.meta();
    require(m.at("role") == "receiver" && m.at("state") == "verified",
            "object has not been verified");
    auto o = ObjectDescriptor::parse(m.at("object"));
    static std::atomic<uint64_t> sequence{};
    auto temp = destination.parent_path() /
                ("xlink-export-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                 std::to_string(++sequence));
    require(std::filesystem::create_directory(temp), "cannot reserve export staging directory");
    struct Cleanup {
        Path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{temp};
    auto file = temp / "object";
    std::ofstream out(file, std::ios::binary);
    require(out && scan_blocks(db, o.size, &out) == o.sha256, "export integrity check failed");
    out.close();
    require(bool(out), "export close failed");
    std::filesystem::create_hard_link(file, destination);
}
Json TransferSnapshot::json() const {
    auto prefix = incoming ? accepted : peer_confirmed.value_or(resume_offset);
    auto elapsed = progress_us > started_us ? progress_us - started_us : 0;
    return {
        {"transfer_id", transfer},
        {"resume_offset", resume_offset},
        {"progress_elapsed_us", elapsed ? Json(elapsed) : Json(nullptr)},
        {"prefix_bytes_per_s", elapsed && prefix > resume_offset
                                   ? Json(double(prefix - resume_offset) * 1e6 / double(elapsed))
                                   : Json(nullptr)},
        {"protocol_stream_id", stream},
        {"session", session},
        {"service", service},
        {"role", incoming ? "receiver" : "sender"},
        {"state", state},
        {"diagnostic", error},
        {"paused", paused},
        {"source_read", incoming ? Json(nullptr) : Json(source_read)},
        {"locally_queued", incoming ? Json(nullptr) : Json(locally_queued)},
        {"peer_confirmed", peer_confirmed ? Json(*peer_confirmed) : Json(nullptr)},
        {"accepted_prefix", incoming ? Json(accepted) : Json(nullptr)},
        {"durable_offset", durable ? Json(*durable) : Json(nullptr)},
        {"feedback_record",
         feedback_record ? Json{{"record", feedback_record->record},
                                {"interface", feedback_record->ingress.interface},
                                {"link_generation", feedback_record->ingress.link_generation}}
                         : Json(nullptr)},
        {"total", total},
        {"credit_limit", credit},
        {"max_block", max_block},
        {"verified_local", verified},
        {"fin_ack_received", fin_ack}};
}
} // namespace studio
