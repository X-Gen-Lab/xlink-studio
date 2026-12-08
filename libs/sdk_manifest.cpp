#include "studio/deployment/sdk_manifest.hpp"
#include <map>
#include <set>
#include <stdexcept>

namespace studio {
namespace {
void verify(bool matches, const char* message) {
    if (!matches)
        throw std::invalid_argument(message);
}
auto index(const Json& entries, const char* key) {
    verify(entries.is_array(), "SDK manifest collection must be an array");
    std::map<std::string, const Json*> rows;
    for (const auto& item : entries) {
        auto name = item.at(key).get<std::string>();
        verify(!name.empty() && rows.emplace(name, &item).second,
               "duplicate or empty SDK manifest name");
    }
    return rows;
}
const Json& entry(const std::map<std::string, const Json*>& rows, const Json& name) {
    return *rows.at(name.get<std::string>());
}
std::pair<uint16_t, uint16_t> schemaKey(const Json& schema) {
    return {schema.at("id"), schema.at("version")};
}
Json addressOf(const Address& address) {
    return Json::array({address.domain, address.node, address.endpoint, address.generation});
}
} // namespace

bool SdkDeployment::recognizes(const Json& j) {
    return j.contains("studio") && j.contains("runtimes") && j.contains("nodes");
}
SdkDeployment SdkDeployment::load(const Path& path, Json manifest) {
    verify(recognizes(manifest) && manifest.at("format") == 1, "unsupported SDK manifest format");
    const auto& view = manifest.at("studio");
    std::optional<Json> projection;
    if (!view.at("path").is_null()) {
        verify(view.at("path") == "studio.json", "unexpected SDK projection path");
        projection = read_json(path.parent_path() / "studio.json");
    }
    auto resources = read_json(path.parent_path() / "resource_report.json");
    verify(resources.at("format") == 1 && resources.at("deployment") == manifest.at("name") &&
               resources.at("evidence") == "conditional_model",
           "SDK resource report does not match deployment");
    auto runtimes = index(manifest.at("runtimes"), "name");
    auto links = index(manifest.at("links"), "name");
    auto flows = index(manifest.at("flows"), "name");
    verify(resources.at("runtimes").size() == runtimes.size() &&
               resources.at("links").size() == links.size() &&
               resources.at("bounds_us").size() == flows.size(),
           "SDK resource report inventory differs from manifest");
    for (const auto& [name, row] : runtimes)
        verify(resources.at("runtimes").at(name).at("capacity") == row->at("capacity"),
               "SDK resource report runtime capacity differs");
    for (const auto& [name, row] : links)
        verify(resources.at("links").at(name) == row->at("reserved_fraction"),
               "SDK resource report link reservation differs");
    for (const auto& [name, row] : flows)
        verify(resources.at("bounds_us").at(name) == row->at("bound_us"),
               "SDK resource report flow budget differs");
    auto omitted = view.at("omitted_flows").get<std::vector<std::string>>();
    std::set<std::string> unique;
    for (const auto& name : omitted)
        verify(flows.contains(name) && unique.insert(name).second,
               "unknown or repeated omitted Flow");
    return {std::move(manifest), std::move(resources), std::move(projection)};
}

Json SdkDeployment::report() const {
    return {{"origin", "sdk_deployment_manifest"},
            {"manifest_sha256", content_digest(manifest)},
            {"resource_report_sha256", content_digest(resources)},
            {"manifest", manifest},
            {"resource_report", resources}};
}

Deployment SdkDeployment::project() const {
    verify(projection.has_value(),
           "deployment has no Studio CAN projection; use sdk-deployment to inspect it");
    auto prepared = *projection;
    verify(prepared.at("format") == 2 && prepared.at("revision") == manifest.at("name") &&
               !prepared.contains("network") && !prepared.contains("sdk_deployment"),
           "SDK CAN projection does not match manifest");
    auto parsed = Deployment::parse(prepared);
    auto links = index(manifest.at("links"), "name");
    auto schemas = index(manifest.at("schemas"), "name");
    auto flows = index(manifest.at("flows"), "name");
    std::map<uint32_t, const Json*> ids;
    for (const auto& [name, row] : flows)
        verify(ids.emplace(row->at("id"), row).second, "duplicate manifest Flow ID");
    for (const auto& link : parsed.links) {
        const auto& official = *links.at(link.name);
        verify((official.at("kind") == "can_classic" || official.at("kind") == "can_fd") &&
                   official.at("id") == link.id && official.at("generation") == link.generation,
               "SDK CAN link differs from manifest");
    }
    for (const auto& iface : parsed.interfaces)
        verify(iface.id == iface.link, "SDK CAN interface differs from manifest");
    for (const auto& schema : prepared.at("schemas")) {
        const auto& official = entry(schemas, schema.at("name"));
        verify(schemaKey(schema) == schemaKey(official) &&
                   schema.at("size") == official.at("size") &&
                   schema.at("fields").size() == official.at("fields").size(),
               "SDK CAN schema differs from manifest");
        for (size_t i = 0; i < schema.at("fields").size(); ++i) {
            const auto& actual = schema.at("fields").at(i);
            const auto& field = official.at("fields").at(i);
            for (const auto* key : {"name", "type", "offset", "unit"})
                verify(field.at(key) == actual.at(key),
                       "SDK CAN schema field differs from manifest");
            verify(actual.value("scale", 1.) == 1.,
                   "unexpected physical scale in SDK CAN projection");
        }
    }
    std::set<std::string> projected;
    auto path = [&](const Json& flow, InterfaceId iface, uint32_t can, uint64_t generation,
                    const std::string& mode) {
        const auto& link = parsed.link(iface);
        verify(flow.at("requires") == "trusted-link" && !flow.value("source_clock", false) &&
                   flow.at("path").size() == 1,
               "SDK CAN path requires unsupported admission");
        const auto& hop = flow.at("path").at(0);
        const auto& declared = *links.at(link.name);
        auto expected = hop.value("compact", false)       ? "compact"
                        : declared.at("kind") == "can_fd" ? "fd"
                                                          : "classic";
        verify(hop.at("link").get<std::string>() == link.name && hop.at("can_id") == can &&
                   mode == expected && generation == link.generation,
               "SDK CAN binding differs from manifest");
        verify(projected.insert(flow.at("name")).second, "repeated SDK projection Flow");
    };
    verify(parsed.flows.size() == parsed.bindings.size(),
           "SDK projection needs one binding per SAMPLE");
    for (const auto& binding : parsed.bindings) {
        const auto& flow = parsed.flow(binding.flow);
        const auto& official = *ids.at(flow.id);
        verify(flow.kind == "SAMPLE" && official.at("kind") == "sample" &&
                   official.at("source") == addressOf(flow.source) &&
                   official.at("target") == addressOf(flow.destination) &&
                   schemaKey(entry(schemas, official.at("schema"))) ==
                       std::pair{flow.schema, flow.version},
               "SDK SAMPLE projection differs from manifest");
        path(official, binding.interface, binding.can, binding.generation, binding.mode);
    }
    for (const auto& service : parsed.services) {
        const auto& official = *ids.at(service.id);
        const auto& feedback = entry(flows, official.at("feedback"));
        const auto& policy = official.at("reliable");
        verify(((service.kind == "RPC" && official.at("kind") == "request" &&
                 feedback.at("kind") == "response" &&
                 service.response_schema == schemaKey(entry(schemas, feedback.at("schema")))) ||
                (service.kind == "EVENT" && official.at("kind") == "event" &&
                 feedback.at("kind") == "ack" &&
                 policy.at("ack").get<std::string>() == service.ack)) &&
                   service.name == official.at("name").get<std::string>() &&
                   official.at("source") == addressOf(service.source) &&
                   official.at("target") == addressOf(service.target) &&
                   feedback.at("source") == official.at("target") &&
                   feedback.at("target") == official.at("source") &&
                   schemaKey(entry(schemas, official.at("schema"))) == service.request_schema,
               "SDK reliable service differs from manifest");
        verify(official.at("period_us") == service.period_us &&
                   policy.at("retry_us") == service.retry_us &&
                   policy.at("retry_span_us") == service.retry_span_us &&
                   policy.at("residence_us") == service.residence_us &&
                   policy.at("residence_us") == service.silence_us &&
                   policy.at("result_hold_us") == service.hold_us &&
                   policy.at("max_attempts") == service.attempts &&
                   std::max(policy.at("history").get<unsigned>(),
                            official.at("burst").get<unsigned>()) == service.slots,
               "SDK reliable timing differs from manifest");
        path(official, service.interface, service.forward_can, service.mapping, service.mode);
        path(feedback, service.interface, service.feedback_can, service.mapping, service.mode);
    }
    for (const auto& name : manifest.at("studio").at("omitted_flows"))
        verify(projected.insert(name).second, "SDK manifest marks an active binding as omitted");
    verify(projected.size() == flows.size(),
           "SDK projection does not account for all manifest Flows");
    prepared["sdk_deployment"] = report();
    return Deployment::parse(prepared);
}
} // namespace studio
