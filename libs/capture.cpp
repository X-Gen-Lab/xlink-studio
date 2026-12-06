#include "build_info.hpp"
#include "studio/host.hpp"
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <openssl/rand.h>
#include <sqlite3.h>
#include <thread>
namespace studio {
namespace {
constexpr size_t block_records = 256, queue_limit = 8192,
                 block_limit = block_records * (65535 + 160);
constexpr char legacy_signature[] = "XCAPv1\r\n";
constexpr char v2_signature[] = "XCAPv2\r\n";
constexpr char signature[] = "XCAPv3\r\n";
void put(Bytes& b, uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; i++)
        b.push_back(uint8_t(value >> (8 * i)));
}
uint64_t take(const Bytes& b, size_t& pos, unsigned width) {
    if (pos > b.size() || width > b.size() - pos)
        throw std::runtime_error("truncated XCAP record");
    uint64_t value{};
    for (unsigned i = 0; i < width; i++)
        value |= uint64_t(b[pos++]) << (8 * i);
    return value;
}
uint32_t checksum(const Bytes& b) {
    static const auto table = []() {
        std::array<uint32_t, 256> t{};
        for (unsigned i = 0; i < 256; i++) {
            uint32_t n = i;
            for (int k = 0; k < 8; k++)
                n = (n >> 1) ^ ((n & 1) ? 0x82f63b78u : 0);
            t[i] = n;
        }
        return t;
    }();
    uint32_t v = ~0u;
    for (auto c : b)
        v = table[(v ^ c) & 255] ^ (v >> 8);
    return ~v;
}
void write(std::ofstream& f, const Bytes& b) {
    f.write(reinterpret_cast<const char*>(b.data()), b.size());
}
void pack(Bytes& bytes, const Frame& f) {
    put(bytes, f.id, 8);
    put(bytes, f.us, 8);
    put(bytes, f.ingress.interface, 2);
    put(bytes, f.ingress.link_generation, 8);
    put(bytes, f.can, 4);
    put(bytes, f.lost, 4);
    put(bytes, f.flags | (f.media.index() << 14), 2);
    put(bytes, f.dlc, 1);
    put(bytes, f.size, 1);
    bytes.insert(bytes.end(), f.data.begin(), f.data.begin() + f.size);
    if (f.media.index()) {
        auto data = f.bytes();
        put(bytes, data.size(), 2);
        if (auto d = std::get_if<Datagram>(&f.media)) {
            put(bytes, d->sender.size(), 1);
            bytes.insert(bytes.end(), d->sender.begin(), d->sender.end());
            put(bytes, d->port, 2);
        }
        bytes.insert(bytes.end(), data.begin(), data.end());
    }
}
Frame unpack(const Bytes& bytes, size_t& at, unsigned version) {
    Frame f;
    f.id = take(bytes, at, 8);
    f.us = take(bytes, at, 8);
    if (version == 3) {
        f.ingress.interface = take(bytes, at, 2);
        f.ingress.link_generation = take(bytes, at, 8);
    }
    f.can = take(bytes, at, 4);
    f.lost = take(bytes, at, 4);
    f.flags = take(bytes, at, 2);
    f.dlc = take(bytes, at, 1);
    f.size = take(bytes, at, 1);
    if (f.size > 64 || f.dlc > 15 || f.size > bytes.size() - at)
        throw std::runtime_error("invalid capture frame size");
    std::copy_n(bytes.begin() + at, f.size, f.data.begin());
    at += f.size;
    unsigned media = f.flags >> 14;
    f.flags &= 0x3fff;
    if (media) {
        if (version == 1 || media > 2 || f.size || f.flags)
            throw std::runtime_error("invalid capture media");
        size_t n = take(bytes, at, 2);
        Datagram d;
        if (media == 2) {
            size_t len = take(bytes, at, 1);
            if (len > bytes.size() - at)
                throw std::runtime_error("truncated sender");
            d.sender.assign(bytes.begin() + at, bytes.begin() + at + len);
            at += len;
            d.port = take(bytes, at, 2);
        }
        if (n > bytes.size() - at)
            throw std::runtime_error("truncated media payload");
        Bytes data(bytes.begin() + at, bytes.begin() + at + n);
        at += n;
        if (media == 1)
            f.media = StreamChunk{std::move(data)};
        else {
            d.bytes = std::move(data);
            f.media = std::move(d);
        }
    }
    return f;
}
struct Index {
    sqlite3* db{};
    sqlite3_stmt* insert{};
    ~Index() {
        sqlite3_finalize(insert);
        sqlite3_close(db);
    }
    void open(const Path& dir) {
        auto filename = (dir / "index.sqlite").u8string();
        if (sqlite3_open(reinterpret_cast<const char*>(filename.c_str()), &db) != SQLITE_OK)
            throw std::runtime_error("open capture index");
        if (sqlite3_exec(db,
                         "CREATE TABLE blocks(first_id INTEGER PRIMARY KEY, first_us INTEGER, "
                         "file_offset INTEGER, count INTEGER)",
                         nullptr, nullptr, nullptr) != SQLITE_OK ||
            sqlite3_prepare_v2(db, "INSERT INTO blocks VALUES(?,?,?,?)", -1, &insert, nullptr) !=
                SQLITE_OK)
            throw std::runtime_error("initialize capture index");
    }
    void add(const Frame& f, int64_t offset, unsigned count) {
        sqlite3_bind_int64(insert, 1, f.id);
        sqlite3_bind_int64(insert, 2, f.us);
        sqlite3_bind_int64(insert, 3, offset);
        sqlite3_bind_int(insert, 4, count);
        if (sqlite3_step(insert) != SQLITE_DONE)
            throw std::runtime_error("write capture index");
        sqlite3_reset(insert);
    }
};
} // namespace
struct Recorder::State {
    std::map<InterfaceId, uint64_t> generations;
    Index index;
    std::ofstream file;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Frame> queue;
    size_t queued_bytes{};
    bool stopping{}, clean{};
    std::exception_ptr error;
    std::thread worker;
    State(const Path& p, const Deployment& d, const std::string& source) {
        for (const auto& iface : d.interfaces)
            generations.emplace(iface.id, d.ingress(iface.id).link_generation);
        if (!std::filesystem::create_directory(p))
            throw std::runtime_error("capture path already exists");
        std::ofstream manifest(p / "manifest.json");
        manifest.exceptions(std::ios::badbit | std::ios::failbit);
        std::array<uint8_t, 16> session_id{};
        if (RAND_bytes(session_id.data(), session_id.size()) != 1)
            throw std::runtime_error("session identity unavailable");
        manifest << Json{{"format", 3},
                         {"session_id", hex(session_id.data(), session_id.size())},
                         {"source", source},
                         {"connection", 1},
                         {"record_file", "records.xcap"},
                         {"clock", (source == "virtual" || source == "network-lab")
                                       ? "virtual-us"
                                       : "host-monotonic-us"},
                         {"deploy_sha256", content_digest(d.document)},
                         {"studio_version", build::version},
                         {"sdk_version", build::sdk_version},
                         {"sdk_commit",
                          build::sdk_commit[0] ? Json(build::sdk_commit) : Json(nullptr)},
                         {"deployment", d.document}}
                        .dump();
        manifest.close();
        index.open(p);
        file.open(p / "records.xcap", std::ios::binary);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.write(signature, 8);
        file.flush();
        worker = std::thread([this] {
            try {
                run();
            } catch (...) {
                std::lock_guard guard(mutex);
                error = std::current_exception();
                stopping = true;
                cv.notify_all();
            }
        });
    }
    void run() {
        for (;;) {
            std::vector<Frame> frames;
            {
                std::unique_lock lock(mutex);
                cv.wait(lock, [&] { return stopping || !queue.empty(); });
                if (!stopping && queue.size() < block_records)
                    cv.wait_for(lock, std::chrono::milliseconds(25),
                                [&] { return stopping || queue.size() >= block_records; });
                if (queue.empty() && stopping)
                    break;
                size_t n = std::min(queue.size(), block_records);
                frames.assign(queue.begin(), queue.begin() + n);
                for (auto& f : frames)
                    queued_bytes -= f.bytes().size();
                queue.erase(queue.begin(), queue.begin() + n);
                cv.notify_all();
            }
            Bytes data;
            data.reserve(frames.size() * 40);
            for (auto& f : frames)
                pack(data, f);
            Bytes header;
            put(header, data.size(), 4);
            put(header, frames.size(), 4);
            put(header, checksum(data), 4);
            auto offset = file.tellp();
            write(file, header);
            write(file, data);
            file.flush();
            index.add(frames.front(), offset, frames.size());
        }
        if (clean) {
            Bytes end(12, 0);
            write(file, end);
            file.flush();
        }
        file.close();
    }
    void stop(bool complete) {
        {
            std::lock_guard guard(mutex);
            if (!stopping) {
                stopping = true;
                clean = complete;
            }
            cv.notify_all();
        }
        if (worker.joinable())
            worker.join();
    }
};
Recorder::Recorder(const Path& p, const Deployment& d, std::string source)
    : state_(std::make_unique<State>(p, d, source)) {}
Recorder::~Recorder() {
    if (state_)
        state_->stop(false);
}
void Recorder::append(Frame f) {
    if (f.size > 64 || f.bytes().size() > 65535 ||
        (std::holds_alternative<Datagram>(f.media) &&
         std::get<Datagram>(f.media).sender.size() > 127))
        throw std::invalid_argument("bad frame size");
    auto& s = *state_;
    if (f.ingress.interface) {
        auto expected = s.generations.find(f.ingress.interface);
        if (expected == s.generations.end() || expected->second != f.ingress.link_generation)
            throw std::invalid_argument("frame scope differs from the capture deployment");
    } else if (f.ingress.link_generation || !(f.flags & Tick)) {
        throw std::invalid_argument("capture frame requires an interface identity");
    }
    std::unique_lock lock(s.mutex);
    s.cv.wait(lock, [&] {
        return s.stopping || (s.queue.size() < queue_limit &&
                              s.queued_bytes + f.bytes().size() <= 8 * 1024 * 1024);
    });
    if (s.error)
        std::rethrow_exception(s.error);
    if (s.stopping)
        throw std::runtime_error("capture closed");
    s.queued_bytes += f.bytes().size();
    s.queue.push_back(std::move(f));
    if (s.queue.size() == 1 || s.queue.size() == block_records)
        s.cv.notify_one();
}
void Recorder::finish() {
    state_->stop(true);
    if (state_->error)
        std::rethrow_exception(state_->error);
}
struct Replay::State {
    Deployment deployment;
    CaptureInfo info;
    std::string source, session_id;
    std::ifstream file;
    std::vector<Frame> batch;
    size_t cursor{};
    bool ended{};
    unsigned version{};
    uint64_t last_us{};
    explicit State(const Path& p) {
        auto manifest = read_json(p / "manifest.json");
        source = manifest.value("source", "");
        session_id = manifest.value("session_id", "");
        const auto& format = manifest.at("format");
        if (format != 1 && format != 3)
            throw std::runtime_error("unknown capture version");
        if ((format == 3 || manifest.contains("deploy_sha256")) &&
            manifest.at("deploy_sha256") != content_digest(manifest.at("deployment")))
            throw std::runtime_error("deployment snapshot digest mismatch");
        deployment = Deployment::parse(manifest.at("deployment"));
        file.open(p / (format == 3 ? "records.xcap" : "frames.xcap"), std::ios::binary);
        char magic[8];
        if (!file.read(magic, 8))
            throw std::runtime_error("incomplete XCAP signature");
        if (format == 3 && std::equal(magic, magic + 8, signature))
            version = 3;
        else if (format == 1 && std::equal(magic, magic + 8, v2_signature))
            version = 2;
        else if (format == 1 && std::equal(magic, magic + 8, legacy_signature))
            version = 1;
        else
            throw std::runtime_error("invalid XCAP signature");
    }
    void block() {
        Bytes header(12);
        if (!file.read(reinterpret_cast<char*>(header.data()), 12)) {
            ended = true;
            return;
        }
        size_t pos{};
        auto size = take(header, pos, 4), count = take(header, pos, 4), crc = take(header, pos, 4);
        if (!size && !count && !crc) {
            if (file.peek() != EOF)
                throw std::runtime_error("data after XCAP footer");
            info.complete = true;
            ended = true;
            return;
        }
        if (!count || count > block_records || size < count * (version == 3 ? 38 : 28) ||
            size > block_limit)
            throw std::runtime_error("invalid XCAP block header");
        Bytes data(size);
        if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
            ended = true;
            return;
        }
        if (checksum(data) != crc)
            throw std::runtime_error("XCAP checksum mismatch");
        batch.clear();
        cursor = 0;
        pos = 0;
        for (unsigned i = 0; i < count; i++) {
            auto f = unpack(data, pos, version);
            if (version == 3 && !(f.flags & Tick) && !f.ingress.interface)
                throw std::runtime_error("XCAPv3 record missing interface");
            if (!(f.flags & Tick) || f.ingress.interface || f.ingress.link_generation)
                deployment.resolve(f.ingress);
            if (f.id != info.frames + i + 1 || f.us < last_us)
                throw std::runtime_error("invalid XCAP order");
            batch.push_back(f);
            last_us = f.us;
            if (f.flags & Gap)
                info.gaps += f.lost;
        }
        if (pos != data.size())
            throw std::runtime_error("XCAP block has trailing data");
        info.frames += count;
        ++info.blocks;
    }
};
Replay::Replay(const Path& p) : state_(std::make_unique<State>(p)) {}
Replay::~Replay() = default;
const Deployment& Replay::deployment() const {
    return state_->deployment;
}
const std::string& Replay::source() const {
    return state_->source;
}
const std::string& Replay::session_identity() const {
    return state_->session_id;
}
const CaptureInfo& Replay::info() const {
    return state_->info;
}
std::optional<Frame> Replay::next() {
    auto& s = *state_;
    if (s.cursor == s.batch.size() && !s.ended)
        s.block();
    if (s.ended)
        return {};
    return s.batch.at(s.cursor++);
}
std::optional<Frame> archive_frame(const Path& path, uint64_t id) {
    if (!id)
        return {};
    Replay reader(path);
    auto& state = *reader.state_;
    auto index = (path / "index.sqlite").u8string();
    sqlite3* db = nullptr;
    sqlite3_stmt* stmt = nullptr;
    int64_t first = 0, offset = 0;
    if (id <= INT64_MAX &&
        sqlite3_open_v2(reinterpret_cast<const char*>(index.c_str()), &db, SQLITE_OPEN_READONLY,
                        nullptr) == SQLITE_OK &&
        sqlite3_prepare_v2(db,
                           "SELECT first_id,file_offset FROM blocks WHERE first_id<=? ORDER BY "
                           "first_id DESC LIMIT 1",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(id));
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            first = sqlite3_column_int64(stmt, 0);
            offset = sqlite3_column_int64(stmt, 1);
        }
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    if (first > 0 && offset >= 8 && id - uint64_t(first) < block_records) {
        state.file.seekg(offset);
        state.info.frames = first - 1;
        try {
            state.block();
            auto n = id - uint64_t(first);
            if (n < state.batch.size() && state.batch[n].id == id)
                return state.batch[n];
        } catch (const std::exception&) {
        } // Retry the authoritative stream when the optional index is stale.
    }
    Replay sequential(path);
    while (auto f = sequential.next()) {
        if (f->id == id)
            return f;
        if (f->id > id)
            break;
    }
    return {};
}
} // namespace studio
