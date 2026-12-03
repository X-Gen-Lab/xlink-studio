#include "studio/host.hpp"
#include <algorithm>
#include <map>
namespace studio {
Json upstream_idl(const Deployment& project, uint32_t id, const std::string& name) {
    auto flow = std::find_if(project.flows.begin(), project.flows.end(),
                             [&](auto& f) { return f.id == id; });
    if (flow == project.flows.end())
        throw std::invalid_argument("unknown Flow");
    auto schema = project.schema(*flow);
    if (!schema || schema->fields.empty())
        throw std::invalid_argument("no usable payload schema");
    auto fields = schema->fields;
    std::sort(fields.begin(), fields.end(), [](auto& a, auto& b) { return a.offset < b.offset; });
    const std::map<std::string, std::pair<unsigned, std::string>> types = {{"u8", {1, "uint8"}},
                                                                           {"u16", {2, "uint16"}},
                                                                           {"i16", {2, "int16"}},
                                                                           {"u32", {4, "uint32"}},
                                                                           {"i32", {4, "int32"}}};
    Json payload = Json::array();
    size_t cursor = 0;
    for (auto& field : fields) {
        if (field.offset != cursor)
            throw std::invalid_argument("upstream IDL requires densely packed fields");
        auto& [size, type] = types.at(field.type);
        payload.push_back({{"name", field.name}, {"type", type}});
        cursor += size;
    }
    if (cursor != schema->size)
        throw std::invalid_argument("upstream IDL cannot represent unnamed trailing bytes");
    return {{"name", name},
            {"port_id", flow->source.endpoint},
            {"version", schema->version},
            {"fields", payload}};
}
} // namespace studio
