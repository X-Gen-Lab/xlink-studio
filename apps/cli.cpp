#include "session_cli.hpp"
#include "studio/analysis/diagnostics.hpp"
#include "studio/analysis/query.hpp"
#include "studio/deployment/sdk_manifest.hpp"
#include "studio/providers.hpp"
#include "studio/runtime/network.hpp"
#include "studio/services/lab.hpp"
#ifdef STUDIO_QT_IO
#include <QCoreApplication>
#endif
#include <chrono>
#include <fstream>
#include <iostream>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <set>
using namespace studio;
namespace {
struct Options {
    std::map<std::string, std::string> values;
    bool take_flag(const std::string& key) {
        return values.erase(key) > 0;
    }
    std::string take(const std::string& key, std::string fallback = "") {
        auto it = values.find(key);
        if (it == values.end())
            return fallback;
        auto val = it->second;
        values.erase(it);
        return val;
    }
    void done() {
        if (!values.empty())
            throw std::invalid_argument("unexpected option " + values.begin()->first);
    }
};
Options options(int argc, char** argv) {
    Options o;
    for (int i = 2; i < argc; i++) {
        std::string k = argv[i], v;
        if (!k.starts_with("--"))
            throw std::invalid_argument("expected option, got " + k);
        if (k != "--capture-only" && k != "--fd" && k != "--raw-only" && k != "--summary" &&
            k != "--participant" && k != "--ready" && k != "--drop-response" && k != "--router") {
            if (++i >= argc)
                throw std::invalid_argument("missing value for " + k);
            v = argv[i];
        }
        if (!o.values.emplace(k, v).second)
            throw std::invalid_argument("duplicate " + k);
    }
    return o;
}
IngressIdentity selected_ingress(Options& args, const Deployment& project) {
    auto requested = args.take("--interface-id");
    if (requested.empty() && project.legacy_input)
        return {};
    if (requested.empty() && project.interfaces.size() != 1)
        throw std::invalid_argument("provide --interface-id for a multi-interface deployment");
    auto id = requested.empty() ? project.interfaces.front().id : number(requested);
    if (!id || id > UINT16_MAX)
        throw std::invalid_argument("invalid interface ID");
    return project.ingress(static_cast<InterfaceId>(id));
}
const char* help = R"(XLink Studio / single-hop diagnostic tools
  xlink-cli simulate [--project FILE] [--count N] [--seed N] [--period-us N]
                     [--fault none|duplicate|drop-last|delay|corrupt] [--capture NEW_DIR] [--capture-only] [--summary]
  xlink-cli inspect --can-id ID --data HEX [--project FILE | --raw-only] [--interface-id ID] [--fd]
  xlink-cli query --session DIR --where EXPRESSION [--after RECORD] [--limit 1..200]
  xlink-cli replay --session DIR [--from-us N] [--summary]
  xlink-cli topology --project FILE [--service N | --compare FILE]
  xlink-cli network-lab --project FILE (--service N | --group N) --data HEX [--authorization REF] [--drop-response] [--capture DIR]
  xlink-cli validate --project FILE
  xlink-cli idl --project FILE --flow ID --name TypeName
  xlink-cli lab-run --project FILE --plan FILE --output NEW_DIRECTORY
  xlink-cli object-describe --file FILE --type NAME
  xlink-cli stream-manifest --manifest DATABASE
  xlink-cli stream-export --manifest DATABASE --output NEW_FILE
  xlink-cli budget --input FILE
  xlink-cli listen --interface NAME [--interface-id ID] [--project FILE] [--seconds N] [--ready] [--capture NEW_DIR] [--capture-only] [--summary]
  xlink-cli send --participant --interface NAME --can-id EXTENDED_ID --data HEX [--fd]
  xlink-cli publish-sample --participant --interface NAME --project FILE --flow ID
                           --data HEX [--interface-id ID] [--sequence N] [--count N]
                           --residence-us N [--period-us N] [--lifetime-us N]
  xlink-cli session --project FILE [--participant] (--interface NAME [--interface-id ID] | --ports FILE)
                    [--isolation-ref REFERENCE --generation-store FILE] [--echo-service ID] [--accept-event ID] [--capture NEW_DIRECTORY]
  xlink-cli can-trace --session DIR
  xlink-cli can-devices [--plugin NAME]
  xlink-cli sdk-deployment --manifest FILE
  xlink-cli analyze --session DIR [--compare REFERENCE_DIR]
  xlink-cli pcapng --session DIR > capture.pcapng
  xlink-cli providers
  xlink-cli example
)";
} // namespace
int main(int argc, char** argv) {
    try {
#ifdef STUDIO_QT_IO
        QCoreApplication app(argc, argv);
#endif
        if (argc < 2 || std::string(argv[1]) == "--help") {
            std::cout << help;
            return 0;
        }
        std::string cmd = argv[1];
        auto args = options(argc, argv);
        if (cmd == "query") {
            auto file = args.take("--session");
            TrafficQuery query(args.take("--where"));
            auto after = std::stoull(args.take("--after", "0"));
            auto limit = number(args.take("--limit", "100"));
            args.done();
            std::cout << query_archive(file, query, after, limit).dump() << "\n";
            return 0;
        }
        if (cmd == "analyze") {
            auto path = args.take("--session");
            auto reference = args.take("--compare");
            args.done();
            auto report = analyze(path);
            if (!reference.empty()) {
                auto previous = analyze(reference);
                report["comparison"] = compare_diagnostics(report, previous);
                report["comparison"]["reference_complete"] = previous.at("complete");
            }
            std::cout << report.dump(2) << "\n";
            return report["complete"] == true ? 0 : 3;
        }
#ifdef STUDIO_QT_IO
        if (cmd == "can-devices") {
            auto plugin = args.take("--plugin");
            args.done();
            std::cout << can_devices(plugin).dump() << "\n";
            return 0;
        }
#endif
        if (cmd == "providers") {
            args.done();
            Json result = Json::array();
            for (auto& p : providers())
                result.push_back({{"name", p.name},
                                  {"geometry", p.geometry},
                                  {"can_fd", p.can_fd},
                                  {"raw_send", p.raw_send},
                                  {"hardware_timestamp", p.hardware_timestamp},
                                  {"hardware_listen_only_confirmed", p.confirmed_listen_only}});
            std::cout << result.dump() << "\n";
            return 0;
        }
        if (cmd == "example") {
            args.done();
            std::cout << Deployment::example().document.dump(2) << "\n";
            return 0;
        }
        if (cmd == "can-trace") {
            auto path = args.take("--session");
            args.done();
            Replay capture(path);
            while (auto f = capture.next()) {
                if (f->flags & Gap)
                    throw std::runtime_error("Capture contains a reported gap");
                if (f->flags & (Tick | LocalTx | LocalEcho))
                    continue;
                if (f->media.index())
                    throw std::invalid_argument("CAN reference trace requires CAN records");
                std::cout << Json{{"record", f->id},  {"interface", f->ingress.interface},
                                  {"can_id", f->can}, {"flags", f->flags},
                                  {"dlc", f->dlc},    {"data", hex(f->data.data(), f->size)}}
                                 .dump()
                          << "\n";
            }
            if (!capture.info().complete)
                throw std::runtime_error("Incomplete CAN capture");
            return 0;
        }
        if (cmd == "pcapng") {
            auto dir = args.take("--session");
            args.done();
#ifdef _WIN32
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            return export_pcapng(dir, std::cout).complete ? 0 : 3;
        }
        if (cmd == "object-describe") {
            auto file = std::filesystem::u8path(args.take("--file"));
            auto type = args.take("--type");
            args.done();
            std::cout << describe_object(file, type).json().dump() << "\n";
            return 0;
        }
        if (cmd == "stream-manifest" || cmd == "stream-export") {
            auto manifest = std::filesystem::u8path(args.take("--manifest"));
            if (cmd == "stream-manifest") {
                args.done();
                std::cout << inspect_transfer_manifest(manifest).dump() << "\n";
            } else {
                auto dest = std::filesystem::u8path(args.take("--output"));
                args.done();
                export_verified_object(manifest, dest);
            }
            return 0;
        }
        if (cmd == "budget") {
            auto path = args.take("--input");
            args.done();
            std::cout << budget(read_json(path)).dump() << "\n";
            return 0;
        }
        if (cmd == "sdk-deployment") {
            auto file = std::filesystem::u8path(args.take("--manifest"));
            args.done();
            auto generated = SdkDeployment::load(file, read_json(file));
            if (generated.projection)
                generated.project();
            std::cout << generated.report().dump(2) << "\n";
            return 0;
        }
        auto project = args.take("--project");
        auto d = project.empty() ? Deployment::example() : Deployment::load(project);
        if (cmd == "lab-run") {
            auto plan = args.take("--plan"), out = args.take("--output");
            args.done();
            if (plan.empty() || out.empty())
                throw std::invalid_argument("Provide --plan and --output");
            auto result = execute_lab(d, read_json(plan), std::filesystem::u8path(out));
            std::cout << result.dump(2) << "\n";
            return result.at("passed") == true ? 0 : 3;
        }
        if (cmd == "topology") {
            auto capture = args.take("--session");
            if (!capture.empty()) {
                auto until = args.take("--through-us");
                std::optional<uint64_t> cursor;
                if (!until.empty())
                    cursor = std::stoull(until);
                args.done();
                if (!project.empty())
                    throw std::invalid_argument("use the capture-bound deployment");
                std::cout << observed_network(capture, cursor).dump(2) << "\n";
                return 0;
            }
            auto id = args.take("--service"), candidate = args.take("--compare");
            args.done();
            if (!candidate.empty() && !id.empty())
                throw std::invalid_argument("select service or comparison");
            if (!candidate.empty()) {
                std::cout << compare_networks(d, Deployment::load(candidate)).dump(2) << "\n";
                return 0;
            }
            if (!d.network)
                throw std::invalid_argument("project has no routed network");
            if (!id.empty() && number(id) > UINT16_MAX)
                throw std::invalid_argument("service outside network profile");
            std::cout << (id.empty() ? d.network->snapshot() : d.network->path(number(id))).dump(2)
                      << "\n";
            return 0;
        }
        if (cmd == "network-lab") {
            auto service = number(args.take("--service", "0")),
                 group = number(args.take("--group", "0"));
            if (service > UINT16_MAX || group > UINT16_MAX)
                throw std::invalid_argument("network identity outside profile");
            NetworkExperiment x{uint16_t(service), uint16_t(group),
                                unhex(args.take("--data"), 4096), args.take("--authorization"),
                                args.take_flag("--drop-response")};
            auto path = args.take("--capture");
            args.done();
            std::unique_ptr<Recorder> rec;
            if (!path.empty())
                rec = std::make_unique<Recorder>(path, d, "network-lab");
            auto result = run_network_lab(d, x, rec.get());
            if (rec)
                rec->finish();
            std::cout << result.dump(2) << "\n";
            return result.at("completed") == true ? 0 : 3;
        }
        if (args.take_flag("--raw-only") || (cmd == "listen" && project.empty())) {
            auto j = d.document;
            j["flows"] = Json::array();
            j.erase("services");
            if (!d.legacy_input)
                j["bindings"] = Json::array();
            d = Deployment::parse(j);
        }
        if (cmd == "idl") {
            auto flow = number(args.take("--flow"));
            auto name = args.take("--name");
            args.done();
            std::cout << upstream_idl(d, flow, name).dump(2) << "\n";
            return 0;
        }
        if (cmd == "validate") {
            args.done();
            Engine validate(d);
            Json summary{{"revision", d.revision}, {"flows", d.flows.size()}};
            if (!d.services.empty())
                summary["services"] = d.services.size();
            if (d.document.contains("sdk_deployment")) {
                const auto& origin = d.document.at("sdk_deployment");
                summary["manifest_sha256"] = origin.at("manifest_sha256");
                summary["omitted_flows"] = origin.at("manifest").at("studio").at("omitted_flows");
            }
            std::cout << summary.dump() << "\n";
            return 0;
        }
        if (cmd == "session") {
            if (project.empty())
                throw std::invalid_argument("session requires an explicit project");
            bool participant = args.take_flag("--participant");
            auto config = args.take("--ports");
            std::vector<PortConfig> ports;
            if (config.empty()) {
                auto source = args.take("--interface");
                auto ingress = selected_ingress(args, d);
                if (!ingress.interface)
                    ingress = d.ingress(1);
                ports.push_back(
                    {source, ingress, participant ? PortMode::Participant : PortMode::Observer});
            } else {
                auto items = read_json(config);
                if (!items.is_array())
                    throw std::invalid_argument("expected port array");
                for (auto& item : items) {
                    const auto& n = item.at("interface");
                    if (!n.is_number_unsigned() || !n.get<uint64_t>() ||
                        n.get<uint64_t>() > UINT16_MAX)
                        throw std::invalid_argument("invalid interface ID");
                    auto role = item.value("role", std::string("observer"));
                    if (role != "observer" && !(role == "participant" && participant))
                        throw std::invalid_argument("invalid or unauthorized port role");
                    ports.push_back(
                        {item.at("source").get<std::string>(), d.ingress(n.get<InterfaceId>()),
                         role == "participant" ? PortMode::Participant : PortMode::Observer});
                    if (item.contains("local_node")) {
                        const auto& node = item.at("local_node");
                        if (!node.is_array() || node.size() != 3 || !node[0].is_number_unsigned() ||
                            !node[1].is_number_unsigned() || !node[2].is_number_unsigned() ||
                            node[0].get<uint64_t>() > UINT16_MAX ||
                            node[1].get<uint64_t>() > UINT16_MAX)
                            throw std::invalid_argument(
                                "expected local_node [domain,node,generation]");
                        ports.back().local_node =
                            NodeIdentity{node[0].get<uint16_t>(), node[1].get<uint16_t>(),
                                         node[2].get<uint64_t>()};
                    }
                }
            }
            std::optional<TransactionActivation> reliable;
            auto isolation = args.take("--isolation-ref"), store = args.take("--generation-store");
            auto echo = args.take("--echo-service"), consume = args.take("--accept-event");
            if (!isolation.empty()) {
                if (!participant)
                    throw std::invalid_argument("reliable operations require --participant");
                reliable.emplace();
                reliable->isolation_reference = isolation;
                reliable->generation_store =
                    store.empty() ? default_generation_store() : std::filesystem::u8path(store);
                if (!echo.empty()) {
                    auto id = number(echo);
                    auto& r = d.service(id);
                    if (r.kind != "RPC" || r.response_schema != r.request_schema)
                        throw std::invalid_argument(
                            "echo requires identical request and response schemas");
                    reliable->handlers.emplace(id, [](std::span<const uint8_t> request) {
                        return BusinessReply{0, Bytes(request.begin(), request.end())};
                    });
                }
                if (!consume.empty()) {
                    auto id = number(consume);
                    if (d.service(id).kind != "EVENT")
                        throw std::invalid_argument("expected EVENT");
                    reliable->handlers.emplace(
                        id, [](std::span<const uint8_t>) { return BusinessReply{}; });
                }
            } else if (!store.empty() || !echo.empty() || !consume.empty())
                throw std::invalid_argument("provide --isolation-ref for reliable activation");
            for (auto& p : ports)
                if (p.mode == PortMode::Participant && !p.local_node) {
                    if (reliable)
                        for (auto& r : d.services)
                            if (r.interface == p.ingress.interface) {
                                auto node = NodeIdentity::from(
                                    reliable->handlers.contains(r.id) ? r.target : r.source);
                                if (p.local_node && p.local_node != node)
                                    throw std::invalid_argument("select local_node in --ports");
                                p.local_node = node;
                            }
                    for (const auto& b : d.bindings) {
                        if (b.interface != p.ingress.interface)
                            continue;
                        const auto& f = d.flow(b.flow);
                        if (f.kind != "SAMPLE")
                            continue;
                        auto node = NodeIdentity::from(f.source);
                        if (p.local_node && p.local_node != node)
                            throw std::invalid_argument(
                                "multiple SAMPLE publishers: select local_node in --ports");
                        p.local_node = node;
                    }
                }
            std::optional<NetworkActivation> routing;
            auto route_echo = args.take("--route-echo");
            if (args.take_flag("--router")) {
                if (!d.network || !reliable || !participant)
                    throw std::invalid_argument("router requires participant ports, deployed "
                                                "network and isolation reference");
                routing.emplace();
                if (!route_echo.empty()) {
                    auto id = number(route_echo);
                    if (!id || id > UINT16_MAX ||
                        d.network->calls.at(id).request_schema !=
                            d.network->calls.at(id).response_schema)
                        throw std::invalid_argument("routed echo requires identical schemas");
                    routing->handlers.emplace(id, [](std::span<const uint8_t> bytes) {
                        return BusinessReply{0, Bytes(bytes.begin(), bytes.end())};
                    });
                }
            } else if (!route_echo.empty())
                throw std::invalid_argument("route-echo requires router mode");
            auto capture = std::filesystem::u8path(args.take("--capture"));
            args.done();
            return run_session_cli(d, std::move(ports), std::move(reliable), std::move(routing),
                                   std::move(capture));
        }
        if (cmd == "publish-sample") {
            if (!args.take_flag("--participant") || project.empty())
                throw std::invalid_argument(
                    "sample publication requires --participant and --project");
            auto source = args.take("--interface");
            auto ingress = selected_ingress(args, d);
            if (!ingress.interface)
                ingress = d.ingress(1);
            SamplePublication cfg;
            cfg.flow = number(args.take("--flow"));
            cfg.sequence = number(args.take("--sequence", "1"));
            cfg.count = number(args.take("--count", "1"));
            cfg.period_us = number(args.take("--period-us", "10000"));
            cfg.lifetime_us = number(args.take("--lifetime-us", "100000"));
            cfg.residence_us = number(args.take("--residence-us"));
            cfg.payload = unhex(args.take("--data"), 4096);
            args.done();
            auto local = NodeIdentity::from(d.flow(cfg.flow).source);
            return run_publication(d, {source, ingress, PortMode::Participant, local},
                                   std::move(cfg));
        }
        if (cmd == "inspect" || cmd == "send") {
            bool fd = args.take_flag("--fd");
            auto bytes = unhex(args.take("--data"));
            Frame frame;
            frame.can = number(args.take("--can-id"));
            frame.size = bytes.size();
            frame.dlc = dlc_for_size(bytes.size());
            if ((!fd && bytes.size() > 8) || frame.can > 0x1fffffff)
                throw std::invalid_argument("invalid CAN geometry");
            if (fd)
                frame.flags |= FD;
            std::copy(bytes.begin(), bytes.end(), frame.data.begin());
            frame.id = 1;
            if (cmd == "inspect") {
                frame.ingress = selected_ingress(args, d);
                args.done();
                Engine engine(d);
                std::cout << engine.ingest(frame).json().dump() << "\n";
                return 0;
            }
            if (!args.take_flag("--participant"))
                throw std::invalid_argument(
                    "transmission requires --participant and an explicit interface");
            auto iface = args.take("--interface");
            args.done();
            std::cout << Json{{"state", submit_one(iface, frame)}}.dump() << "\n";
            return 0;
        }
        bool summary = args.take_flag("--summary");
        auto start = std::chrono::steady_clock::now();
        std::map<std::string, uint64_t> counts;
        uint64_t count{};
        if (cmd == "replay") {
            Replay replay(args.take("--session"));
            auto from = std::stoull(args.take("--from-us", "0"));
            args.done();
            Session s(replay.deployment(), [&](const Observation& o) {
                if (o.raw.us >= from) {
                    ++counts[o.state];
                    if (!summary)
                        std::cout << o.json().dump() << "\n";
                }
            });
            while (auto f = replay.next())
                s.process(*f);
            auto& info = replay.info();
            std::cerr << Json{{"complete", info.complete},
                              {"records", info.frames},
                              {"blocks", info.blocks},
                              {"lost", info.gaps},
                              {"states", counts}}
                             .dump()
                      << "\n";
            return info.complete ? 0 : 3;
        }
        Simulation cfg;
        auto iface = args.take("--interface");
        uint32_t seconds = 0;
        IngressIdentity ingress;
        std::function<void()> ready;
        if (cmd == "simulate") {
            cfg.count = number(args.take("--count", "1"));
            cfg.seed = number(args.take("--seed", "1"));
            cfg.period_us = number(args.take("--period-us", "10000"));
            cfg.fault = args.take("--fault", "none");
        } else if (cmd == "listen") {
            if (iface.empty())
                throw std::invalid_argument("provide --interface");
            seconds = number(args.take("--seconds", "10"));
            ingress = selected_ingress(args, d);
            if (args.take_flag("--ready"))
                ready = [] { std::cerr << R"({"ready":true})" << std::endl; };
        } else
            throw std::invalid_argument("unknown command " + cmd);
        auto path = args.take("--capture");
        bool capture_only = args.take_flag("--capture-only");
        if (capture_only && path.empty())
            throw std::invalid_argument("--capture-only requires --capture");
        args.done();
        std::unique_ptr<Recorder> rec;
        if (!path.empty())
            rec = std::make_unique<Recorder>(path, d, cmd == "simulate" ? "virtual" : iface);
        Session session(
            d,
            [&](const Observation& o) {
                ++count;
                ++counts[o.state];
                if (!summary)
                    std::cout << o.json().dump() << "\n";
            },
            rec.get());
        uint64_t raw_count = 0;
        auto emit = [&](const Frame& f) {
            ++raw_count;
            if (capture_only) {
                auto owned = f;
                owned.id = raw_count;
                if (!(owned.flags & Tick))
                    owned.ingress = d.resolve(owned.ingress);
                rec->append(std::move(owned));
            } else
                session.process(f);
            return true;
        };
        if (cmd == "simulate")
            simulate(d, cfg, emit);
        else {
            acquire(
                iface, seconds,
                [&](Frame f) {
                    f.ingress = ingress;
                    return emit(f);
                },
                [] { return false; }, ready);
        }
        if (rec)
            rec->finish();
        auto elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cerr << Json{{"observations", count},
                          {"raw_records", raw_count},
                          {"elapsed_s", elapsed},
                          {"states", counts}}
                         .dump()
                  << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 2;
    }
}
