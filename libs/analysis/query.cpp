#include "studio/analysis/query.hpp"
#include <cctype>
#include <cmath>
namespace studio {
namespace {
bool ident(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
}
bool compare(const Json& actual, const Json& wanted, std::string_view op) {
    if (!(actual.is_number() && wanted.is_number()) && actual.type() != wanted.type())
        return false;
    if (op == "==")
        return actual == wanted;
    if (op == "!=")
        return actual != wanted;
    if (op == "<")
        return actual < wanted;
    if (op == "<=")
        return actual <= wanted;
    if (op == ">")
        return actual > wanted;
    return actual >= wanted;
}
} // namespace
TrafficQuery::TrafficQuery(std::string_view expression) {
    if (expression.size() > 4096)
        throw std::invalid_argument("Query exceeds 4096 bytes");
    size_t i = 0;
    auto spaces = [&] {
        while (i < expression.size() && std::isspace(static_cast<unsigned char>(expression[i])))
            ++i;
    };
    auto fail = [&] {
        throw std::invalid_argument("Invalid query near byte " + std::to_string(i + 1));
    };
    spaces();
    while (i < expression.size()) {
        size_t start = i;
        while (i < expression.size() && ident(expression[i]))
            ++i;
        std::string field(expression.substr(start, i - start));
        spaces();
        std::string op;
        for (auto test : {"==", "!=", "<=", ">=", "<", ">"})
            if (expression.substr(i).starts_with(test)) {
                op = test;
                i += op.size();
                break;
            }
        if (op.empty() || terms_.size() >= 32)
            fail();
        spaces();
        if (i >= expression.size())
            fail();
        start = i;
        bool quoted = expression[i] == '"';
        if (quoted) {
            ++i;
            bool escaped = false;
            while (i < expression.size()) {
                char c = expression[i++];
                if (c == '"' && !escaped)
                    break;
                if (c == '\\' && !escaped)
                    escaped = true;
                else
                    escaped = false;
            }
        } else
            while (i < expression.size() && expression[i] != '&' &&
                   !std::isspace(static_cast<unsigned char>(expression[i])))
                ++i;
        auto text = std::string(expression.substr(start, i - start));
        if (text.empty())
            fail();
        Json v = Json::parse(text, nullptr, false);
        if (v.is_discarded() && !quoted && (field == "direction" || field == "status"))
            v = text;
        bool numeric = field == "domain" || field == "node" || field == "flow" || field == "can" ||
                       field == "record" || field == "time_us";
        bool name = field == "interface" || field == "service";
        if (numeric && !v.is_number_unsigned())
            fail();
        else if (name && !v.is_number_unsigned() && !v.is_string())
            fail();
        else if (field.starts_with("signal.") && field.size() > 7) {
            if (!v.is_number() || !std::isfinite(v.get<double>()))
                fail();
        } else if (field == "status" || field == "direction" || field == "identity") {
            if (!v.is_string())
                fail();
        } else if (!numeric && !name)
            fail();
        if (v.is_string() && op != "==" && op != "!=")
            fail();
        terms_.push_back({std::move(field), std::move(op), std::move(v)});
        spaces();
        if (i == expression.size())
            break;
        if (!expression.substr(i).starts_with("&&"))
            fail();
        i += 2;
        spaces();
        if (i == expression.size())
            fail();
    }
}
bool TrafficQuery::matches(const Observation& o, const Deployment& d) const {
    for (const auto& t : terms_) {
        Json v;
        const auto& f = t.field;
        if (f == "identity") {
            bool known = false, matched = false;
            for (auto prefix : {"source", "destination"}) {
                auto node = std::string(prefix) + "_node",
                     generation = std::string(prefix) + "_generation";
                if (!o.detail.contains("domain") || !o.detail.contains(node) ||
                    !o.detail.contains(generation))
                    continue;
                auto& g = o.detail.at(generation);
                if (!g.is_number_integer())
                    continue;
                known = true;
                auto key =
                    o.detail.at("domain").dump() + "/" + o.detail.at(node).dump() + "/" + g.dump();
                matched |= key == t.value.get_ref<const std::string&>();
            }
            if (!known || (t.op == "==" ? !matched : matched))
                return false;
            continue;
        }
        if (f == "interface") {
            if (t.value.is_string()) {
                if (!o.raw.ingress.interface)
                    return false;
                v = d.link(o.raw.ingress.interface).name;
            } else
                v = o.raw.ingress.interface;
        } else if (f == "record")
            v = o.raw.id;
        else if (f == "time_us")
            v = o.raw.us;
        else if (f == "can") {
            if (o.raw.media.index())
                return false;
            v = o.raw.can;
        } else if (f == "direction")
            v = o.raw.flags & LocalTx ? "TX" : o.raw.flags & LocalEcho ? "LOCAL_ECHO" : "RX";
        else if (f == "status")
            v = o.state;
        else if (f == "node") {
            bool seen = false, match = t.op == "!=";
            for (auto key : {"source_node", "destination_node"})
                if (o.detail.contains(key)) {
                    seen = true;
                    bool m = compare(o.detail.at(key), t.value, t.op);
                    match = t.op == "!=" ? match && m : match || m;
                }
            if (!seen || !match)
                return false;
            continue;
        } else if (f.starts_with("signal.")) {
            if (o.detail.contains("fields"))
                for (auto& item : o.detail.at("fields"))
                    if (item.at("name") == f.substr(7))
                        v = item.at("value");
        } else if (o.detail.contains(f)) {
            v = o.detail.at(f);
            if (f == "service" && t.value.is_string() && v.is_number_unsigned())
                for (const auto& s : d.services)
                    if (s.id == v) {
                        v = s.name;
                        break;
                    }
        }
        if (v.is_null() || !compare(v, t.value, t.op))
            return false;
    }
    return true;
}
Json query_archive(const Path& directory, const TrafficQuery& query, uint64_t after,
                   uint32_t limit) {
    if (!limit || limit > 200)
        throw std::invalid_argument("Archive page must contain 1–200 observations");
    Replay replay(directory);
    Json rows = Json::array();
    uint64_t next = after;
    bool more = false;
    Session session(replay.deployment(), [&](const Observation& o) {
        if (o.raw.id <= after || !query.matches(o, replay.deployment()))
            return;
        if (rows.size() == limit) {
            more = true;
            return;
        }
        rows.push_back({{"record", o.raw.id},
                        {"time_us", o.raw.us},
                        {"interface", o.raw.ingress.interface},
                        {"state", o.state},
                        {"flow", o.detail.value("flow", Json(nullptr))}});
        next = o.raw.id;
    });
    while (!more) {
        auto f = replay.next();
        if (!f)
            break;
        session.process(*f);
    }
    return {{"origin", "reanalysis"},
            {"archive_session", replay.session_identity()},
            {"deployment_digest", content_digest(replay.deployment().document)},
            {"rows", std::move(rows)},
            {"after", next},
            {"more", more},
            {"complete_archive", more ? Json(nullptr) : Json(replay.info().complete)}};
}
} // namespace studio
