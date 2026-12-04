#include "default.hpp"
#include "studio/host.hpp"
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <openssl/evp.h>
#include <set>
#include <stdexcept>
#include <xlink/codec/compact.h>
#include <xlink/transport/budget.h>
namespace studio {
static void require(bool cond, const char* why) {
    if (!cond)
        throw std::invalid_argument(why);
}
static uint64_t bounded(const Json& j, uint64_t max) {
    require(j.is_number_unsigned() || (j.is_number_integer() && j.get<int64_t>() >= 0),
            "expected unsigned integer");
    auto n = j.get<uint64_t>();
    require(n <= max, "integer outside range");
    return n;
}
std::string content_digest(const Json& document) {
    auto canonical = document.dump();
    std::array<unsigned char, EVP_MAX_MD_SIZE> out{};
    unsigned len = 0;
    if (EVP_Digest(canonical.data(), canonical.size(), out.data(), &len, EVP_sha256(), nullptr) !=
        1)
        throw std::runtime_error("could not calculate deployment digest");
    return hex(out.data(), len);
}
Json read_json(const Path& p) {
    if (std::filesystem::file_size(p) > 1024 * 1024)
        throw std::runtime_error("JSON exceeds 1 MiB");
    std::ifstream file(p);
    return Json::parse(file);
}
static Address address(const Json& a) {
    require(a.is_array() && a.size() == 3, "address requires node, endpoint and generation");
    Address v{uint16_t(bounded(a.at(0), 65535)), uint16_t(bounded(a.at(1), 65535)),
              bounded(a.at(2), UINT64_MAX)};
    require(v.node && v.endpoint && v.generation, "inactive address");
    return v;
}
Deployment Deployment::parse(const Json& j) {
    if (j.dump().size() > 1000000)
        throw std::invalid_argument("deployment exceeds capture snapshot budget");
    Deployment d;
    d.document = j;
    require(j.at("format") == 1, "unsupported deployment format");
    d.domain = bounded(j.at("domain"), 65535);
    require(d.domain > 0, "invalid domain");
    d.revision = j.at("revision");
    d.link = j.at("link");
    const auto& schemas = j.at("schemas");
    const auto& flows = j.at("flows");
    require(schemas.is_array() && flows.is_array() && schemas.size() <= 256 && flows.size() <= 256,
            "invalid deployment capacity");
    std::set<std::pair<uint16_t, uint16_t>> keys;
    for (const auto& s : schemas) {
        Schema v;
        v.id = bounded(s.at("id"), 65535);
        v.version = bounded(s.at("version"), 65535);
        v.size = bounded(s.at("size"), 4096);
        v.name = s.at("name");
        require(keys.emplace(v.id, v.version).second, "duplicate schema");
        std::set<std::string> names;
        std::vector<bool> used(v.size);
        for (const auto& item : s.at("fields")) {
            Field f;
            f.name = item.at("name");
            f.type = item.at("type");
            f.offset = bounded(item.at("offset"), 4096);
            f.unit = item.value("unit", "");
            f.scale = item.value("scale", 1.0);
            require(names.insert(f.name).second && std::isfinite(f.scale), "invalid field");
            unsigned n = f.type == "i16" || f.type == "u16"   ? 2
                         : f.type == "i32" || f.type == "u32" ? 4
                         : f.type == "u8"                     ? 1
                                                              : 0;
            require(n && f.offset + n <= v.size, "invalid field extent/type");
            for (unsigned i = f.offset; i < f.offset + n; i++) {
                require(!used[i], "overlapping fields");
                used[i] = true;
            }
            v.fields.push_back(std::move(f));
        }
        v.digest = content_digest(s);
        d.schemas.push_back(std::move(v));
    }
    std::set<uint32_t> ids, channels;
    for (const auto& item : flows) {
        Flow f;
        f.id = bounded(item.at("id"), UINT32_MAX);
        f.can = bounded(item.at("can_id"), 0x1fffffff);
        if (item.contains("requires")) {
            const auto& requirements = item.at("requires");
            require(requirements.is_array(), "expected requirements list");
            for (auto& entry : requirements)
                require(entry == "trusted-link", "unsupported M3 requirement");
        }
        f.mode = item.at("mode");
        f.kind = item.at("kind");
        f.schema = bounded(item.at("schema"), 65535);
        f.version = bounded(item.at("version"), 65535);
        f.source = address(item.at("source"));
        f.destination = address(item.at("destination"));
        f.generation = bounded(item.at("generation"), UINT64_MAX);
        require(f.id && f.generation && ids.insert(f.id).second && channels.insert(f.can).second,
                "invalid or conflicting mapping");
        require(f.mode == "compact" || f.mode == "classic" || f.mode == "fd", "unknown binding");
        require(f.kind == "SAMPLE" || f.kind == "REQUEST" || f.kind == "RESPONSE",
                "unsupported M3 kind");
        if (item.contains("schema_sha256")) {
            auto s = d.schema(f);
            if (s)
                require(s->digest == item.at("schema_sha256").get<std::string>(),
                        "schema fingerprint mismatch");
        }
        if (f.mode == "compact") {
            require(f.kind == "SAMPLE" && f.schema == XLINK_COMPACT_VELOCITY_I16_SCHEMA,
                    "unsupported Compact contract");
            if (auto s = d.schema(f)) {
                require(s->size == XLINK_COMPACT_PAYLOAD_SIZE && s->fields.size() == 2 &&
                            s->fields[0].type == "i16" && s->fields[0].offset == 0 &&
                            s->fields[1].type == "i16" && s->fields[1].offset == 2,
                        "Compact velocity requires two i16 values");
            }
        }
        for (const auto& other : d.flows) {
            if ((f.mode == "compact" || other.mode == "compact") &&
                ((f.can ^ other.can) & 0x03ffffffU) == 0)
                throw std::invalid_argument("Compact mapping key conflicts across priorities");
            for (auto a : {other.source, other.destination})
                for (auto b : {f.source, f.destination})
                    require(a.node != b.node || a.generation == b.generation,
                            "inconsistent node generation");
        }
        d.flows.push_back(f);
    }
    std::set<uint16_t> declared_nodes;
    for (auto& item : j.value("node_profiles", Json::array())) {
        NodeProfile node;
        node.node = bounded(item.at("node"), 65535);
        node.device = item.at("device");
        node.uid = item.value("uid", "");
        node.runtime = item.at("runtime");
        require(node.node && declared_nodes.insert(node.node).second,
                "multiple owners for one logical node");
        d.nodes.push_back(std::move(node));
    }
    if (j.contains("endpoint_schemas")) {
        using EndpointKey = std::pair<uint16_t, uint16_t>;
        std::map<EndpointKey, const Json*> endpoints;
        for (auto& item : j.at("endpoint_schemas")) {
            EndpointKey key{uint16_t(bounded(item.at("node"), 65535)),
                            uint16_t(bounded(item.at("endpoint"), 65535))};
            require(endpoints.emplace(key, &item).second, "duplicate endpoint declaration");
        }
        for (auto& flow : d.flows)
            for (const auto& [address, direction] :
                 {std::pair{flow.source, "publish"}, std::pair{flow.destination, "receive"}}) {
                auto it = endpoints.find({address.node, address.endpoint});
                require(it != endpoints.end(), "undeclared endpoint");
                bool allowed = false;
                for (auto& c : it->second->at("contracts"))
                    allowed |= c.at("direction") == direction && c.at("kind") == flow.kind &&
                               c.at("schema") == flow.schema && c.at("version") == flow.version;
                require(allowed, "endpoint schema does not admit this Flow");
            }
    }
    return d;
}
const Schema* Deployment::schema(const Flow& f) const {
    for (auto& s : schemas)
        if (s.id == f.schema && s.version == f.version)
            return &s;
    return nullptr;
}
Deployment Deployment::example() {
    return parse(Json::parse(default_deployment));
}
Deployment Deployment::load(const Path& p) {
    auto root = read_json(p);
    if (!root.contains("workspace_format"))
        return parse(root);
    require(root.at("workspace_format") == 1, "unsupported workspace format");
    auto resource = [&](const char* name) {
        auto& ref = root.at(name);
        auto file = std::filesystem::u8path(ref.at("file").get<std::string>());
        auto doc = read_json(p.parent_path() / file);
        require(ref.at("sha256") == content_digest(doc), "workspace resource digest mismatch");
        return doc;
    };
    auto manifest = resource("deployment");
    manifest["schemas"] = resource("types");
    manifest["endpoint_schemas"] = resource("endpoints");
    manifest["node_profiles"] = resource("devices");
    require(manifest.dump().size() <= 900000, "resolved workspace exceeds capture snapshot budget");
    return parse(manifest);
}
std::string hex(const uint8_t* p, size_t n) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s;
}
Bytes unhex(const std::string& s) {
    require(s.size() % 2 == 0 && s.size() <= 128, "expected at most 64 hex bytes");
    Bytes out;
    for (size_t i = 0; i < s.size(); i += 2) {
        unsigned n;
        auto [p, e] = std::from_chars(s.data() + i, s.data() + i + 2, n, 16);
        require(e == std::errc{} && p == s.data() + i + 2, "invalid hex");
        out.push_back(n);
    }
    return out;
}
uint32_t number(const std::string& s) {
    size_t pos{};
    auto n = std::stoull(s, &pos, 0);
    require(pos == s.size() && n <= UINT32_MAX && s[0] != '-', "invalid number");
    return uint32_t(n);
}
uint8_t dlc_for_size(size_t n) {
    constexpr unsigned sizes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    for (unsigned i = 0; i < 16; i++)
        if (sizes[i] == n)
            return i;
    throw std::invalid_argument("invalid CAN DLC size");
}
std::string status_name(int n) {
    constexpr const char* names[] = {"ok",          "invalid",   "no_space", "busy",   "not_found",
                                     "unsupported", "io",        "timeout",  "denied", "corrupt",
                                     "duplicate",   "exhausted", "cancelled"};
    return n >= 0 && n < 13 ? names[n] : "unknown";
}
Json Observation::json() const {
    auto data = raw.bytes();
    Json result = {
        {"record", raw.id},   {"time_us", raw.us}, {"can_id", raw.can},
        {"flags", raw.flags}, {"dlc", raw.dlc},    {"data", hex(data.data(), data.size())},
        {"lost", raw.lost},   {"state", state},    {"detail", detail}};
    if (auto packet = std::get_if<Datagram>(&raw.media)) {
        result["media"] = "datagram";
        result["sender"] = packet->sender;
        result["port"] = packet->port;
    } else if (std::holds_alternative<StreamChunk>(raw.media))
        result["media"] = "byte-stream";
    else
        result["media"] = "can";
    if (raw.media.index()) {
        result.erase("can_id");
        result.erase("dlc");
    }
    result["direction"] = raw.flags & LocalTx     ? "local-submit"
                          : raw.flags & LocalEcho ? "local-echo"
                                                  : "input";
    return result;
}
Json budget(const Json& j) {
    auto u32 = [](const Json& v) { return uint32_t(bounded(v, UINT32_MAX)); };
    auto u16 = [](const Json& v) { return uint16_t(bounded(v, UINT16_MAX)); };
    xlink_transport_demand_t job{u32(j.at("frame_us")), u32(j.at("period_us")),
                                 u32(j.at("deadline_us")), u16(j.at("frames"))};
    xlink_transport_bounds_t b{};
    std::vector<xlink_transport_interference_t> higher;
    if (j.contains("bounds")) {
        const auto& v = j.at("bounds");
        b = {u32(v.at("lower_frame_us")), u32(v.at("carry_in_us")), u32(v.at("other_us")),
             u16(v.at("committed_frames"))};
    }
    for (const auto& v : j.at("higher"))
        higher.push_back({u32(v.at("cost_us")), u32(v.at("period_us")), u32(v.at("jitter_us")),
                          u16(v.at("burst"))});
    xlink_transport_response_t result{};
    auto status = xlink_transport_admit(&job, j.contains("bounds") ? &b : nullptr, higher.data(),
                                        higher.size(), &result);
    Json out = {{"status", status_name(status)}, {"basis", "model"}, {"inputs", j}};
    if (status == XLINK_OK) {
        out["channel_us"] = result.channel_us;
        out["adoption_us"] = result.total_us;
        out["slack_us"] = result.slack_us;
    }
    return out;
}
} // namespace studio
