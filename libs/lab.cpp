#include "studio/services/lab.hpp"
#include "studio/runtime/network.hpp"
#include <fstream>

namespace studio {
namespace {
void save(const Path& file, const Json& value) {
    std::ofstream out(file, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << value.dump(2) << '\n';
    out.close();
}
void keys(const Json& value, std::initializer_list<std::string_view> allowed) {
    if (!value.is_object())
        throw std::invalid_argument("Expected plan object");
    for (auto it = value.begin(); it != value.end(); ++it)
        if (std::find(allowed.begin(), allowed.end(), it.key()) == allowed.end())
            throw std::invalid_argument("Unknown plan key: " + it.key());
}
struct Trial {
    NetworkExperiment experiment;
    std::vector<Json> expectations;
};
std::vector<Trial> compile(const Deployment& d, const Json& plan) {
    keys(plan, {"name", "environment", "steps"});
    auto name = plan.at("name").get<std::string>();
    auto& steps = plan.at("steps");
    if (!d.network || name.empty() || name.size() > 128 || plan.at("environment") != "virtual" ||
        !steps.is_array() || steps.empty() || steps.size() > 128)
        throw std::invalid_argument("Expected a named virtual network plan with 1–128 steps");
    bool drop = false;
    std::vector<Trial> trials;
    for (const auto& action : steps) {
        keys(action, {"inject_fault", "rpc", "multicast", "expect"});
        if (action.size() != 1)
            throw std::invalid_argument("One action per step");
        auto it = action.begin();
        auto& config = it.value();
        if (it.key() == "inject_fault") {
            keys(config, {"type", "count"});
            if (drop || config.at("type") != "drop_response" || config.at("count") != 1)
                throw std::invalid_argument("Expected one dropped RPC response");
            drop = true;
        } else if (it.key() == "expect") {
            if (trials.empty() || drop || !config.is_object() || config.empty() ||
                config.size() > 32)
                throw std::invalid_argument("Expect must follow an invocation");
            for (auto& [pointer, _] : config.items()) {
                Json::json_pointer checked(pointer);
                if (pointer.empty())
                    throw std::invalid_argument("Empty evidence pointer");
            }
            trials.back().expectations.push_back(config);
        } else {
            if (!trials.empty() && trials.back().expectations.empty())
                throw std::invalid_argument("Missing expectation");
            bool rpc = it.key() == "rpc";
            if (rpc)
                keys(config, {"service", "hex", "authorization"});
            else
                keys(config, {"group", "hex"});
            auto& identity = config.at(rpc ? "service" : "group");
            if (!identity.is_number_unsigned() || identity.get<uint64_t>() > UINT16_MAX)
                throw std::invalid_argument("Invalid service/group");
            auto id = identity.get<uint16_t>();
            NetworkExperiment x;
            if (rpc) {
                d.network->calls.at(id);
                x.service = id;
                x.drop_first_response = drop;
                x.authorization = config.value("authorization", "");
            } else {
                if (drop)
                    throw std::invalid_argument("Fault requires RPC");
                d.network->groups.at(id);
                x.group = id;
            }
            x.payload = unhex(config.at("hex"), 4096);
            trials.push_back({std::move(x), {}});
            drop = false;
        }
    }
    if (drop || trials.empty() || trials.back().expectations.empty())
        throw std::invalid_argument("Incomplete plan");
    return trials;
}
} // namespace
Json execute_lab(const Deployment& d, const Json& plan, const Path& directory) {
    auto trials = compile(d, plan);
    if (!std::filesystem::create_directory(directory))
        throw std::runtime_error("Choose a new result directory");
    auto digest = content_digest(d.document);
    Json report = {{"format", 1},
                   {"name", plan.at("name")},
                   {"origin", "simulation"},
                   {"deployment_digest", digest},
                   {"passed", true},
                   {"trials", Json::array()}};
    save(directory / "plan.json", plan);
    for (size_t i = 0; i < trials.size(); ++i) {
        auto name = "trial-" + std::to_string(i + 1) + ".xcap";
        auto path = directory / name;
        Recorder rec(path, d, "network-lab");
        auto observed = run_network_lab(d, trials[i].experiment, &rec);
        rec.finish();
        Replay replay(path);
        Json row = {{"archive", name},
                    {"capture_session", replay.session_identity()},
                    {"checks", Json::array()}};
        for (const auto& expect : trials[i].expectations) {
            for (const auto& [pointer, wanted] : expect.items()) {
                Json::json_pointer key(pointer);
                bool found = observed.contains(key);
                auto value = found ? observed.at(key) : Json(nullptr);
                bool ok = found && value == wanted;
                row["checks"].push_back({{"pointer", pointer},
                                         {"present", found},
                                         {"expected", wanted},
                                         {"actual", value},
                                         {"passed", ok}});
                if (!ok)
                    report["passed"] = false;
            }
        }
        std::ofstream journal(path / "events.xevt", std::ios::binary);
        journal.exceptions(std::ios::failbit | std::ios::badbit);
        journal << Json{{"format", 1},
                        {"origin", "simulation"},
                        {"kind", "network_trial_settled"},
                        {"session", replay.session_identity()},
                        {"deployment_digest", digest},
                        {"clock", "virtual"},
                        {"elapsed_us", observed.at("elapsed_us")},
                        {"raw_records", Json::array()},
                        {"result", observed}}
                       .dump()
                << '\n';
        journal.close();
        report["trials"].push_back(std::move(row));
    }
    save(directory / "report.json", report);
    return report;
}
} // namespace studio
