#include "default.hpp"
#include "studio/host.hpp"
#include "studio/deployment/sdk_manifest.hpp"
#include "studio/services/topology.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <openssl/evp.h>
#include <set>
#include <stdexcept>
#include <tuple>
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
static Address address(const Json& a, uint16_t legacy_domain) {
    size_t first = legacy_domain ? 0 : 1;
    require(a.is_array() && a.size() == first + 3, "invalid endpoint identity");
    Address v{uint16_t(bounded(a.at(first), UINT16_MAX)),
              uint16_t(bounded(a.at(first + 1), UINT16_MAX)), bounded(a.at(first + 2), UINT64_MAX),
              legacy_domain ? legacy_domain : uint16_t(bounded(a.at(0), UINT16_MAX))};
    require(v.domain && v.node && v.endpoint && v.generation, "inactive address");
    return v;
}
const ReliableService& Deployment::service(uint32_t id) const {
    for (auto& s : services)
        if (s.id == id)
            return s;
    throw std::invalid_argument("unknown reliable service");
}
const Schema& Deployment::schema(std::pair<uint16_t, uint16_t> key) const {
    for (auto& s : schemas)
        if (std::pair{s.id, s.version} == key)
            return s;
    throw std::invalid_argument("unknown reliable schema");
}
Deployment Deployment::parse(const Json& j) {
    if (j.dump().size() > 1000000)
        throw std::invalid_argument("deployment exceeds capture snapshot budget");
    Deployment d;
    d.document = j;
    d.legacy_input = j.at("format") == 1;
    require(d.legacy_input || j.at("format") == 2, "unsupported deployment format");
    uint16_t legacy_domain{};
    if (d.legacy_input) {
        legacy_domain = bounded(j.at("domain"), UINT16_MAX);
        require(legacy_domain != 0, "invalid domain");
        d.links.push_back({1, j.at("link"), 1});
        d.interfaces.push_back({1, 1});
    } else {
        const auto& links = j.at("links");
        const auto& interfaces = j.at("interfaces");
        require(links.is_array() && !links.empty() && links.size() <= 256 &&
                    interfaces.is_array() && !interfaces.empty() && interfaces.size() <= 256,
                "invalid link or interface inventory");
        std::set<LinkId> link_ids;
        for (const auto& item : links) {
            Link link{LinkId(bounded(item.at("id"), UINT16_MAX)), item.at("name"),
                      bounded(item.at("generation"), UINT64_MAX)};
            require(link.id && link.generation && !link.name.empty() &&
                        link_ids.insert(link.id).second,
                    "invalid or duplicate link");
            d.links.push_back(std::move(link));
        }
        std::set<InterfaceId> interface_ids;
        for (const auto& item : interfaces) {
            Interface iface{InterfaceId(bounded(item.at("id"), UINT16_MAX)),
                            LinkId(bounded(item.at("link"), UINT16_MAX))};
            require(iface.id && link_ids.contains(iface.link) &&
                        interface_ids.insert(iface.id).second,
                    "invalid or duplicate interface");
            d.interfaces.push_back(iface);
        }
    }
    d.revision = j.at("revision");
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
    std::set<uint32_t> ids;
    std::map<std::pair<uint16_t, uint16_t>, uint64_t> generations;
    Json bindings = d.legacy_input ? Json::array() : j.at("bindings");
    for (const auto& item : flows) {
        Flow f;
        f.id = bounded(item.at("id"), UINT32_MAX);
        if (item.contains("requires")) {
            const auto& requirements = item.at("requires");
            require(requirements.is_array(), "expected requirements list");
            for (auto& entry : requirements)
                require(entry == "trusted-link", "unsupported M3 requirement");
        }
        f.kind = item.at("kind");
        f.schema = bounded(item.at("schema"), 65535);
        f.version = bounded(item.at("version"), 65535);
        f.source = address(item.at("source"), legacy_domain);
        f.destination = address(item.at("destination"), legacy_domain);
        require(f.id && ids.insert(f.id).second, "invalid or duplicate flow");
        require(f.kind == "SAMPLE" || f.kind == "REQUEST" || f.kind == "RESPONSE",
                "unsupported M3 kind");
        for (auto endpoint : {f.source, f.destination}) {
            auto [entry, inserted] =
                generations.emplace(std::pair{endpoint.domain, endpoint.node}, endpoint.generation);
            require(inserted || entry->second == endpoint.generation,
                    "inconsistent node generation");
        }
        if (d.legacy_input)
            bindings.push_back({{"interface", 1},
                                {"flow", f.id},
                                {"can_id", item.at("can_id")},
                                {"mode", item.at("mode")},
                                {"generation", item.at("generation")}});
        if (item.contains("schema_sha256")) {
            auto s = d.schema(f);
            if (s)
                require(s->digest == item.at("schema_sha256").get<std::string>(),
                        "schema fingerprint mismatch");
        }
        d.flows.push_back(std::move(f));
    }
    require(bindings.is_array() && bindings.size() <= 1024, "invalid binding inventory");
    std::set<std::pair<InterfaceId, uint32_t>> interface_channels;
    for (const auto& item : bindings) {
        ChannelBinding binding{uint32_t(bounded(item.at("flow"), UINT32_MAX)),
                               uint32_t(bounded(item.at("can_id"), 0x1fffffff)),
                               InterfaceId(bounded(item.at("interface"), UINT16_MAX)),
                               bounded(item.at("generation"), UINT64_MAX), item.at("mode")};
        const auto& link = d.link(binding.interface);
        const auto& f = d.flow(binding.flow);
        require(binding.generation &&
                    interface_channels.emplace(binding.interface, binding.can).second,
                "invalid or conflicting mapping");
        require(f.source.domain == f.destination.domain,
                "single-hop binding requires one address domain");
        require(binding.mode == "compact" || binding.mode == "classic" || binding.mode == "fd",
                "unknown binding");
        if (binding.mode == "compact") {
            require(f.kind == "SAMPLE" && f.schema == XLINK_COMPACT_VELOCITY_I16_SCHEMA,
                    "unsupported Compact contract");
            if (auto s = d.schema(f)) {
                require(s->size == XLINK_COMPACT_PAYLOAD_SIZE && s->fields.size() == 2 &&
                            s->fields[0].type == "i16" && s->fields[0].offset == 0 &&
                            s->fields[1].type == "i16" && s->fields[1].offset == 2,
                        "Compact velocity requires two i16 values");
            }
        }
        for (const auto& other : d.bindings) {
            if (link.id != d.link(other.interface).id)
                continue;
            if (binding.can == other.can)
                require(binding.flow == other.flow && binding.mode == other.mode,
                        "conflicting binding on shared link");
            else if ((binding.mode == "compact" || other.mode == "compact") &&
                     ((binding.can ^ other.can) & 0x03ffffffU) == 0)
                throw std::invalid_argument("Compact mapping key conflicts across priorities");
        }
        d.bindings.push_back(std::move(binding));
    }
    const auto services = j.value("services", Json::array());
    require(services.is_array() && services.size() <= 32, "invalid reliable service inventory");
    std::set<uint32_t> service_ids;
    std::set<std::pair<LinkId, uint32_t>> service_channels;
    for (const auto& v : services) {
        ReliableService r;
        r.id = bounded(v.at("id"), UINT32_MAX);
        r.name = v.at("name");
        r.kind = v.at("kind");
        require(r.id && service_ids.insert(r.id).second && !r.name.empty() &&
                    r.name.size() <= 128 &&
                    (r.kind == "EVENT" || r.kind == "RPC" || r.kind == "STREAM"),
                "invalid reliable service");
        require(v.at("requires") == Json::array({"trusted-link"}),
                "unsupported reliable protection");
        r.source = address(v.at("source"), legacy_domain);
        r.target = address(v.at("target"), legacy_domain);
        require(r.source.domain == r.target.domain && r.source.node != r.target.node,
                "invalid single-hop service endpoints");
        for (auto& a : {r.source, r.target}) {
            auto [it, added] = generations.emplace(std::pair{a.domain, a.node}, a.generation);
            require(added || it->second == a.generation, "inconsistent service node generation");
        }
        auto schema_key = [&](const char* key) {
            auto& ref = v.at(key);
            require(ref.is_array() && ref.size() == 2, "expected [schema,version]");
            auto pair = std::pair{uint16_t(bounded(ref[0], UINT16_MAX)),
                                  uint16_t(bounded(ref[1], UINT16_MAX))};
            d.schema(pair);
            return pair;
        };
        if (r.kind != "STREAM")
            r.request_schema = schema_key("request_schema");
        if (r.kind == "RPC")
            r.response_schema = schema_key("response_schema");
        else if (r.kind == "EVENT") {
            r.ack = v.at("ack");
            require(r.ack == "received" || r.ack == "delivered", "invalid EVENT completion stage");
        }
        r.interface = bounded(v.at("interface"), UINT16_MAX);
        auto link = d.link(r.interface).id;
        r.mode = v.at("mode");
        r.mapping = bounded(v.at("mapping_generation"), UINT64_MAX);
        require((r.mode == "fd" || r.mode == "classic") && r.mapping, "invalid reliable channel");
        r.forward_can = bounded(v.at("forward_can"), 0x1fffffff);
        r.feedback_can = bounded(v.at("feedback_can"), 0x1fffffff);
        for (auto can : {r.forward_can, r.feedback_can}) {
            require(service_channels.emplace(link, can).second, "overlapping reliable CAN paths");
            for (auto& b : d.bindings)
                require(d.link(b.interface).id != link ||
                            (b.can != can &&
                             (b.mode != "compact" || ((b.can ^ can) & 0x03ffffffU) != 0)),
                        "reliable path conflicts with deployed flow");
        }
        for (auto& other : d.services)
            require(other.source != r.source || other.target != r.target || other.kind != r.kind,
                    "ambiguous reliable business binding");
        auto timing = [&](const char* key) { return uint32_t(bounded(v.at(key), UINT32_MAX)); };
        r.retry_us = timing("retry_us");
        if (r.kind != "STREAM")
            r.retry_span_us = timing("retry_span_us");
        r.residence_us = timing("residence_us");
        r.silence_us = timing("silence_us");
        r.hold_us = timing(r.kind == "STREAM" ? "history_us" : "result_hold_us");
        r.period_us = timing("period_us");
        if (r.kind == "STREAM") {
            r.max_block = bounded(v.at("max_block"), 4096);
            r.window = timing("credit_window");
            r.initial_credit = timing("initial_credit");
            r.idle_us = timing("idle_us");
            require(r.max_block && r.window >= r.max_block && r.initial_credit <= r.window &&
                        r.retry_us < r.idle_us && uint64_t(r.idle_us) + r.residence_us <= r.hold_us,
                    "invalid stream resource profile");
        } else
            r.slots = bounded(v.at("slots"), 32);
        r.attempts = bounded(v.at("max_attempts"), 255);
        require((r.kind == "STREAM" || r.slots) && r.attempts && r.retry_us && r.residence_us &&
                    r.period_us && r.hold_us >= r.residence_us && r.silence_us >= r.residence_us &&
                    (uint64_t(r.silence_us) + r.residence_us) *
                            ((999999ULL + r.period_us) / r.period_us) <=
                        126000000ULL,
                "invalid reliable timing or resource profile");
        d.services.push_back(std::move(r));
    }
    using NodeKey = std::pair<uint16_t, uint16_t>;
    std::map<NodeKey, LogicalNode> inventory;
    auto inventory_endpoint = [&](const Address& endpoint) {
        auto& node = inventory[{endpoint.domain, endpoint.node}];
        node.domain = endpoint.domain;
        node.id = endpoint.node;
        node.generation = endpoint.generation;
        if (std::find(node.endpoints.begin(), node.endpoints.end(), endpoint.endpoint) ==
            node.endpoints.end())
            node.endpoints.push_back(endpoint.endpoint);
    };
    for (auto& f : d.flows) {
        inventory_endpoint(f.source);
        inventory_endpoint(f.destination);
    }
    for (auto& r : d.services) {
        inventory_endpoint(r.source);
        inventory_endpoint(r.target);
    }
    if (d.legacy_input) {
        std::set<NodeKey> assigned;
        for (const auto& item : j.value("node_profiles", Json::array())) {
            uint16_t id = bounded(item.at("node"), UINT16_MAX);
            require(id && assigned.emplace(legacy_domain, id).second,
                    "multiple owners for one logical node");
            auto name = item.at("device").get<std::string>();
            auto uid = item.value("uid", "");
            auto device =
                std::find_if(d.devices.begin(), d.devices.end(), [&](const Device& entry) {
                    return entry.name == name && entry.uid == uid;
                });
            if (device == d.devices.end())
                device = d.devices.insert(d.devices.end(), Device{name, uid, {}});
            auto runtime_name = item.at("runtime").get<std::string>();
            auto runtime = std::find_if(
                device->runtimes.begin(), device->runtimes.end(),
                [&](const DeviceRuntime& entry) { return entry.name == runtime_name; });
            if (runtime == device->runtimes.end())
                runtime = device->runtimes.insert(device->runtimes.end(), {runtime_name, {1}, {}});
            auto known = inventory.extract({legacy_domain, id});
            runtime->nodes.push_back(known.empty() ? LogicalNode{legacy_domain, id, 0, {}}
                                                   : std::move(known.mapped()));
        }
    } else {
        auto devices = j.value("devices", Json::array());
        require(devices.is_array(), "expected devices array");
        std::set<NodeKey> assigned;
        std::set<std::string> device_uids;
        for (const auto& item : devices) {
            Device device{item.at("name"), item.at("uid"), {}};
            require(!device.name.empty() && !device.uid.empty() &&
                        device_uids.insert(device.uid).second,
                    "invalid or duplicate device identity");
            std::set<std::string> runtime_names;
            require(item.at("runtimes").is_array(), "expected runtimes array");
            for (const auto& entry : item.at("runtimes")) {
                DeviceRuntime runtime{entry.at("name"), {}, {}};
                require(!runtime.name.empty() && runtime_names.insert(runtime.name).second,
                        "invalid or duplicate runtime");
                require(entry.at("interfaces").is_array() && entry.at("nodes").is_array(),
                        "expected runtime interfaces and nodes arrays");
                std::set<InterfaceId> attachments;
                for (const auto& iface : entry.at("interfaces")) {
                    InterfaceId id = bounded(iface, UINT16_MAX);
                    d.link(id);
                    require(attachments.insert(id).second, "duplicate runtime interface");
                    runtime.interfaces.push_back(id);
                }
                for (const auto& value : entry.at("nodes")) {
                    LogicalNode node{uint16_t(bounded(value.at("domain"), UINT16_MAX)),
                                     uint16_t(bounded(value.at("id"), UINT16_MAX)),
                                     bounded(value.at("generation"), UINT64_MAX),
                                     {}};
                    require(node.domain && node.id && node.generation &&
                                assigned.emplace(node.domain, node.id).second,
                            "invalid or multiply owned logical node");
                    require(value.at("endpoints").is_array(), "expected node endpoints array");
                    std::set<uint16_t> endpoints;
                    for (const auto& endpoint : value.at("endpoints")) {
                        uint16_t id = bounded(endpoint, UINT16_MAX);
                        require(id && endpoints.insert(id).second, "invalid or duplicate endpoint");
                        node.endpoints.push_back(id);
                    }
                    auto inferred = inventory.extract({node.domain, node.id});
                    if (!inferred.empty()) {
                        const auto& expected = inferred.mapped();
                        require(expected.generation == node.generation,
                                "node generation differs from flow");
                        for (auto id : expected.endpoints)
                            require(endpoints.contains(id),
                                    "flow references an undeclared endpoint");
                        auto attached = [&](InterfaceId id) {
                            return std::any_of(runtime.interfaces.begin(), runtime.interfaces.end(),
                                               [&](InterfaceId owner) {
                                                   return d.link(owner).id == d.link(id).id;
                                               });
                        };
                        for (auto& r : d.services)
                            if (NodeIdentity::from(r.source) ==
                                    NodeIdentity{node.domain, node.id, node.generation} ||
                                NodeIdentity::from(r.target) ==
                                    NodeIdentity{node.domain, node.id, node.generation})
                                require(attached(r.interface),
                                        "service runtime is not attached to interface");
                        for (const auto& binding : d.bindings) {
                            const auto& f = d.flow(binding.flow);
                            auto owns = [&](const Address& a) {
                                return a.domain == node.domain && a.node == node.id;
                            };
                            if (owns(f.source) || owns(f.destination))
                                require(attached(binding.interface),
                                        "runtime is not attached to flow link");
                        }
                    }
                    runtime.nodes.push_back(std::move(node));
                }
                device.runtimes.push_back(std::move(runtime));
            }
            d.devices.push_back(std::move(device));
        }
    }
    if (!inventory.empty()) {
        DeviceRuntime unknown{"", {}, {}};
        for (auto& [id, node] : inventory)
            unknown.nodes.push_back(std::move(node));
        d.devices.push_back({"", "", {std::move(unknown)}});
    }
    if (j.contains("endpoint_schemas")) {
        using EndpointKey = std::tuple<uint16_t, uint16_t, uint16_t>;
        std::map<EndpointKey, const Json*> endpoints;
        for (auto& item : j.at("endpoint_schemas")) {
            EndpointKey key{legacy_domain ? legacy_domain
                                          : uint16_t(bounded(item.at("domain"), UINT16_MAX)),
                            uint16_t(bounded(item.at("node"), 65535)),
                            uint16_t(bounded(item.at("endpoint"), 65535))};
            require(endpoints.emplace(key, &item).second, "duplicate endpoint declaration");
        }
        for (auto& flow : d.flows)
            for (const auto& [address, direction] :
                 {std::pair{flow.source, "publish"}, std::pair{flow.destination, "receive"}}) {
                auto it = endpoints.find({address.domain, address.node, address.endpoint});
                require(it != endpoints.end(), "undeclared endpoint");
                bool allowed = false;
                for (auto& c : it->second->at("contracts"))
                    allowed |= c.at("direction") == direction && c.at("kind") == flow.kind &&
                               c.at("schema") == flow.schema && c.at("version") == flow.version;
                require(allowed, "endpoint schema does not admit this Flow");
            }
    }
    if (j.contains("network"))
        d.network = NetworkPlan::compile(d);
    return d;
}
const Schema* Deployment::schema(const Flow& f) const {
    for (auto& s : schemas)
        if (s.id == f.schema && s.version == f.version)
            return &s;
    return nullptr;
}
const Flow& Deployment::flow(uint32_t id) const {
    auto found =
        std::find_if(flows.begin(), flows.end(), [id](const Flow& f) { return f.id == id; });
    require(found != flows.end(), "unknown flow");
    return *found;
}
const Link& Deployment::link(InterfaceId id) const {
    auto iface = std::find_if(interfaces.begin(), interfaces.end(),
                              [id](const Interface& entry) { return entry.id == id; });
    require(iface != interfaces.end(), "unknown interface");
    auto found = std::find_if(links.begin(), links.end(),
                              [&](const Link& entry) { return entry.id == iface->link; });
    require(found != links.end(), "unknown link");
    return *found;
}
IngressIdentity Deployment::ingress(InterfaceId id) const {
    return {id, link(id).generation};
}
IngressIdentity Deployment::resolve(IngressIdentity value) const {
    if (!value.interface && !value.link_generation && legacy_input)
        return ingress(1);
    auto expected = ingress(value.interface);
    require(value == expected, "stale link generation");
    return value;
}
std::string Deployment::link_label() const {
    return links.size() == 1 ? links.front().name : std::to_string(links.size()) + " links";
}
Deployment Deployment::example() {
    return parse(Json::parse(default_deployment));
}
Deployment Deployment::load(const Path& p) {
    auto root = read_json(p);
    if (SdkDeployment::recognizes(root))
        return SdkDeployment::load(p, std::move(root)).project();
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
Bytes unhex(const std::string& s, size_t max_bytes) {
    require(s.size() % 2 == 0, "expected pairs of hex digits");
    if (s.size() / 2 > max_bytes)
        throw std::invalid_argument("hex input exceeds " + std::to_string(max_bytes) + " bytes");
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
    if (raw.ingress.interface) {
        result["interface"] = raw.ingress.interface;
        result["link_generation"] = raw.ingress.link_generation;
        const char* origin = evidence.origin == EvidenceOrigin::LocalDriver ? "local_driver"
                             : evidence.origin == EvidenceOrigin::LocalProtocolRuntime
                                 ? "local_protocol_runtime"
                                 : "raw_observation";
        Json refs = Json::array();
        for (const auto& ref : evidence.raw_records)
            refs.push_back({{"record", ref.record},
                            {"interface", ref.ingress.interface},
                            {"link_generation", ref.ingress.link_generation}});
        result["evidence"] = {{"origin", origin}, {"raw_records", std::move(refs)}};
        if (evidence.channel)
            result["evidence"]["mapping_generation"] = evidence.channel->mapping_generation;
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
