#include "studio/services/transaction.hpp"
#include "sample_lane.hpp"
#include <cstdlib>
namespace studio {
MonoTime transaction_now() {
    return steady_us();
}
Path default_generation_store() {
#ifdef _WIN32
    if (auto* home = std::getenv("LOCALAPPDATA"))
        return Path(home) / "XLinkStudio" / "node-generations.sqlite";
#else
    if (auto* home = std::getenv("XDG_STATE_HOME"))
        return Path(home) / "xlink-studio" / "node-generations.sqlite";
    if (auto* home = std::getenv("HOME"))
        return Path(home) / ".local/state/xlink-studio/node-generations.sqlite";
#endif
    throw std::runtime_error("provide an explicit local generation store");
}
Bytes encode_fields(const Schema& schema, const Json& values) {
    if (!values.is_object() || values.size() != schema.fields.size())
        throw std::invalid_argument("expected all schema fields");
    Bytes bytes(schema.size);
    for (auto& f : schema.fields) {
        auto& v = values.at(f.name);
        if (!v.is_number_integer() || (v.is_number_unsigned() && v.get<uint64_t>() > UINT32_MAX))
            throw std::invalid_argument("expected integer field: " + f.name);
        auto raw = v.get<int64_t>();
        unsigned n = f.type == "u8" ? 1 : f.type.ends_with("16") ? 2 : 4;
        int64_t range = int64_t(1) << (8 * n);
        auto lower = f.type[0] == 'i' ? -range / 2 : 0;
        if (raw < lower || raw >= lower + range)
            throw std::out_of_range(f.name);
        for (unsigned i = 0; i < n; ++i)
            bytes.at(f.offset + i) = uint8_t(uint64_t(raw) >> (8 * i));
    }
    return bytes;
}
namespace {
constexpr const char* states[] = {"admitted", "waiting_feedback", "settled",
                                  "timeout",  "cancelled",        "failed"};
}
Json TransactionChanges::json() const {
    Json items = Json::array();
    for (auto& e : entries)
        items.push_back({{"operation", e.operation},
                         {"state", states[static_cast<int>(e.state)]},
                         {"us", e.us},
                         {"forgotten", e.forgotten}});
    return {{"cursor", cursor}, {"gap", gap}, {"entries", std::move(items)}};
}
Json TransactionSnapshot::json() const {
    const char* outcomes[] = {"unknown", "reported_success", "reported_failure"};
    auto address = [](Address a) {
        return Json::array({a.domain, a.node, a.endpoint, a.generation});
    };
    return {{"operation", operation},
            {"session", session},
            {"service", service},
            {"interface", interface},
            {"source", address(source)},
            {"deployment", revision},
            {"link_generation", link_generation},
            {"mapping_generation", mapping_generation},
            {"request_schema", request_schema},
            {"response_schema", response_schema ? Json(*response_schema) : Json(nullptr)},
            {"target", address(target)},
            {"state", states[static_cast<int>(state)]},
            {"remote", outcomes[static_cast<int>(remote)]},
            {"completion", completion},
            {"message", message},
            {"transaction", transaction ? Json(*transaction) : Json(nullptr)},
            {"admitted_us", admitted},
            {"deadline_us", deadline},
            {"finished_us", terminal() ? Json(finished) : Json(nullptr)},
            {"attempts_us", attempts},
            {"admission_to_first_attempt_us", !attempts.empty() && attempts.front() >= admitted
                                                  ? Json(attempts.front() - admitted)
                                                  : Json(nullptr)},
            {"last_attempt_to_settlement_us",
             terminal() && !attempts.empty() && finished >= attempts.back()
                 ? Json(finished - attempts.back())
                 : Json(nullptr)},
            {"feedback_record", feedback_record ? Json(*feedback_record) : Json(nullptr)},
            {"feedback_frame",
             feedback_frame ? Json{{"can", feedback_frame->can},
                                   {"flags", feedback_frame->flags},
                                   {"us", feedback_frame->us},
                                   {"data", hex(feedback_frame->data.data(), feedback_frame->size)}}
                            : Json(nullptr)},
            {"code", code ? Json(*code) : Json(nullptr)},
            {"operation_key", operation_key},
            {"status", status},
            {"request", hex(request.data(), request.size())},
            {"response", hex(response.data(), response.size())}};
}
} // namespace studio
