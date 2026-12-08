#include "session_cli.hpp"
#include <iostream>
#include <map>
using namespace studio;
namespace {
Json summary(const PublicationSummary& r) {
    return {{"locally_released", r.locally_released},
            {"driver_accepted", r.driver_accepted},
            {"error", r.error ? Json(*r.error) : Json(nullptr)}};
}
const char* state_name(SessionState state) {
    switch (state) {
    case SessionState::Open:
        return "open";
    case SessionState::Starting:
        return "starting";
    case SessionState::Running:
        return "running";
    case SessionState::Stopping:
        return "stopping";
    case SessionState::Closed:
        return "closed";
    case SessionState::Faulted:
        return "faulted";
    }
    throw std::logic_error("invalid session state");
}
Json snapshot(const SessionSnapshot& s) {
    return {{"session", s.id},
            {"state", state_name(s.state)},
            {"queued", s.queued},
            {"refused", s.refused},
            {"received", s.received},
            {"driver_accepted", s.driver_accepted},
            {"locally_released", s.locally_released},
            {"event_drops", s.event_drops},
            {"error", s.error.empty() ? Json(nullptr) : Json(s.error)}};
}
uint32_t integer(const Json& j, const char* key) {
    auto& value = j.at(key);
    if (!value.is_number_unsigned() || value.get<uint64_t>() > UINT32_MAX)
        throw std::invalid_argument(key);
    return value.get<uint32_t>();
}
uint32_t optional_integer(const Json& j, const char* key, uint32_t fallback) {
    return j.contains(key) ? integer(j, key) : fallback;
}
const char* status_name(SubmitStatus s) {
    switch (s) {
    case SubmitStatus::DriverAccepted:
        return "driver_accepted";
    case SubmitStatus::Busy:
        return "busy";
    case SubmitStatus::Denied:
        return "denied";
    case SubmitStatus::Expired:
        return "expired";
    case SubmitStatus::Failed:
        return "failed";
    }
    throw std::logic_error("invalid port status");
}
// Discard overlength records up to their newline, without growing the buffer.
bool read_line(std::string& line) {
    line.clear();
    constexpr size_t limit = 32768;
    for (char c; std::cin.get(c);) {
        if (c == '\n')
            return true;
        if (line.size() <= limit)
            line.push_back(c);
    }
    return !line.empty();
}
} // namespace
int run_publication(const Deployment& d, PortConfig port, SamplePublication request) {
    SessionManager manager(open_transport_port, make_provider_wait);
    auto id = manager.open({DeploymentSnapshot(d), {port}});
    Session observed(d, [](const Observation& ob) { std::cout << ob.json().dump() << '\n'; });
    manager.start(id);
    auto result = manager.publish(id, port.ingress.interface, std::move(request));
    auto read = [&] {
        for (auto& e : manager.takeEvents(id, 1024))
            if (auto* f = std::get_if<Frame>(&e))
                observed.process(std::move(*f));
    };
    while (result.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready)
        read();
    auto completed = result.get();
    manager.stop(id);
    read();
    auto final = manager.inspect(id);
    if (!completed.error && !final.error.empty())
        completed.error = final.error;
    if (final.event_drops)
        std::cerr << Json{{"event_drops", final.event_drops}}.dump() << '\n';
    std::cerr << summary(completed).dump() << '\n';
    return completed.error ? 2 : 0;
}
int run_session_cli(const Deployment& d, std::vector<PortConfig> ports,
                    std::optional<TransactionActivation> activation,
                    std::optional<NetworkActivation> routing, Path capture) {
    SessionManager manager(open_transport_port, make_provider_wait);
    SessionConfig cfg{DeploymentSnapshot(d), std::move(ports)};
    cfg.transactions = std::move(activation);
    cfg.routing = std::move(routing);
    cfg.capture = std::move(capture);
    auto id = manager.open(std::move(cfg));
    manager.start(id);
    std::cout << snapshot(manager.inspect(id)).dump() << std::endl;
    std::map<uint64_t, std::future<PublicationSummary>> results;
    uint64_t next_command{};
    std::string line;
    while (read_line(line))
        try {
            if (line.size() > 32768)
                throw std::invalid_argument("command exceeds 32768 bytes");
            auto j = Json::parse(line);
            auto command = j.at("command").get<std::string>();
            Json reply;
            if (command == "network.inspect") {
                reply = manager.networkSnapshot(id);
            } else if (command == "network.group") {
                auto group = integer(j, "group");
                if (!group || group > UINT16_MAX)
                    throw std::invalid_argument("invalid multicast group");
                reply =
                    manager.publishGroup(id, group, unhex(j.at("data").get<std::string>(), 4096));
            } else if (command == "network.submit") {
                auto service = integer(j, "service");
                if (!service || service > UINT16_MAX)
                    throw std::invalid_argument("invalid routed service");
                reply =
                    manager.submitRouted(id, service, unhex(j.at("data").get<std::string>(), 4096));
            } else if (command == "stream.start") {
                TransferRequest r;
                r.start_paused = j.value("start_paused", false);
                r.object = ObjectDescriptor::parse(j.at("object"));
                auto path = [&](const char* key) {
                    return std::filesystem::u8path(j.at(key).get<std::string>());
                };
                r.manifest = path("manifest");
                r.authorization_reference = j.at("authorization_reference");
                if (j.contains("source_file"))
                    r.source_file = path("source_file");
                if (j.contains("incoming_stream")) {
                    if (!j.at("incoming_stream").is_number_unsigned())
                        throw std::invalid_argument("invalid incoming stream ID");
                    r.incoming_stream = j.at("incoming_stream").get<uint64_t>();
                }
                if (j.contains("receiver_checkpoint"))
                    r.recovery = [p = path("receiver_checkpoint")] {
                        return query_receiver_checkpoint(p);
                    };
                auto transfer = manager.startTransfer(id, integer(j, "service"), std::move(r),
                                                      j.value("auto_credit", true));
                reply = manager.transfer(id, transfer).json();
            } else if (command == "stream.list") {
                reply = Json::array();
                for (auto& r : manager.transfers(id))
                    reply.push_back(r.json());
            } else if (command == "stream.forget") {
                const auto& key = j.at("transfer");
                if (!key.is_number_unsigned())
                    throw std::invalid_argument("invalid transfer ID");
                manager.forgetTransfer(id, key.get<uint64_t>());
                reply = {{"forgotten", key}};
            } else if (command.starts_with("stream.")) {
                auto& value = j.at("transfer");
                if (!value.is_number_unsigned())
                    throw std::invalid_argument("invalid transfer ID");
                auto key = value.get<uint64_t>();
                if (command == "stream.pause" || command == "stream.resume")
                    manager.pauseTransfer(id, key, command == "stream.pause");
                else if (command == "stream.cancel")
                    manager.cancelTransfer(id, key);
                else if (command == "stream.grant")
                    manager.grantTransfer(id, key, integer(j, "limit"));
                else if (command != "stream.inspect")
                    throw std::invalid_argument("unknown stream command");
                reply = manager.transfer(id, key).json();
            } else if (command == "operations" || command == "capabilities") {
                reply = Json::array();
                if (command == "operations") {
                    for (const auto& row : manager.operations(id))
                        reply.push_back(row.json());
                } else {
                    for (const auto& capability : manager.capabilities(id))
                        reply.push_back(capability.json());
                }
            } else if (command == "transaction.submit") {
                auto service = integer(j, "service");
                if (j.contains("data") == j.contains("fields"))
                    throw std::invalid_argument("provide either data or raw integer fields");
                auto& r = d.service(service);
                auto bytes = j.contains("fields")
                                 ? encode_fields(d.schema(r.request_schema), j.at("fields"))
                                 : unhex(j.at("data"), 4096);
                auto deadline = transaction_now() + integer(j, "timeout_us");
                reply = {{"operation",
                          manager.submitTransaction(id, service, std::move(bytes), deadline,
                                                    j.value("operation_key", std::string{}))}};
            } else if (command == "transaction.changes") {
                auto& after = j.at("after");
                if (!after.is_number_unsigned())
                    throw std::invalid_argument("invalid change cursor");
                reply = manager.transactionChanges(id, after.get<uint64_t>()).json();
            } else if (command == "transaction.inspect") {
                auto& operation = j.at("operation");
                if (!operation.is_number_unsigned())
                    throw std::invalid_argument("invalid operation");
                reply = manager.transaction(id, operation.get<uint64_t>()).json();
            } else if (command == "transaction.list") {
                reply = Json::array();
                for (auto& op : manager.transactions(id))
                    reply.push_back(op.json());
            } else if (command == "transaction.cancel" || command == "transaction.forget") {
                auto& op = j.at("operation");
                if (!op.is_number_unsigned())
                    throw std::invalid_argument("invalid operation");
                if (command == "transaction.cancel")
                    manager.cancelTransaction(id, op.get<uint64_t>());
                else
                    manager.forgetTransaction(id, op.get<uint64_t>());
                reply = {{"operation", op}};
            } else if (command == "transaction.services")
                reply = manager.transactionServices(id);
            else if (command == "publish") {
                if (results.size() >= 256 || next_command == UINT64_MAX)
                    throw std::runtime_error("collect outstanding results first");
                SamplePublication p;
                p.flow = integer(j, "flow");
                p.payload = unhex(j.at("data").get<std::string>(), 4096);
                p.sequence = optional_integer(j, "sequence", 1);
                p.count = optional_integer(j, "count", 1);
                p.residence_us = integer(j, "residence_us");
                p.period_us = optional_integer(j, "period_us", p.period_us);
                p.lifetime_us = optional_integer(j, "lifetime_us", p.lifetime_us);
                auto iface = integer(j, "interface");
                if (!iface || iface > UINT16_MAX)
                    throw std::invalid_argument("invalid interface");
                auto future = manager.publish(id, InterfaceId(iface), std::move(p));
                results.emplace(++next_command, std::move(future));
                reply = {{"queued", next_command}};
            } else if (command == "wait") {
                const auto& n = j.at("publication");
                if (!n.is_number_unsigned())
                    throw std::invalid_argument("invalid publication number");
                auto key = n.get<uint64_t>();
                reply = summary(results.at(key).get());
                results.erase(key);
            } else if (command == "events") {
                reply = Json::array();
                for (auto& e : manager.takeEvents(id, optional_integer(j, "limit", 64))) {
                    if (auto* f = std::get_if<Frame>(&e))
                        reply.push_back({{"type", "rx"},
                                         {"session", id},
                                         {"record", f->id},
                                         {"interface", f->ingress.interface},
                                         {"link_generation", f->ingress.link_generation},
                                         {"us", f->us},
                                         {"can", f->can},
                                         {"flags", f->flags},
                                         {"dlc", f->dlc},
                                         {"lost", f->lost},
                                         {"data", hex(f->data.data(), f->size)}});
                    else {
                        auto& h = std::get<FrameHandoff>(e);
                        reply.push_back({{"type", "tx"},
                                         {"state", status_name(h.status)},
                                         {"session", h.ticket.session_generation},
                                         {"ticket", h.ticket.serial},
                                         {"interface", h.interface},
                                         {h.routed             ? "can"
                                          : h.reliable_service ? "service"
                                                               : "flow",
                                          h.flow},
                                         {"us", h.us}});
                    }
                }
            } else if (command == "inspect" || command == "stop") {
                if (command == "stop")
                    manager.stop(id);
                reply = snapshot(manager.inspect(id));
            } else
                throw std::invalid_argument("unknown session command");
            std::cout << reply.dump() << std::endl;
        } catch (const std::exception& e) {
            std::cout << Json{{"error", e.what()}}.dump() << std::endl;
        }
    manager.stop(id);
    auto final = manager.inspect(id);
    if (!final.error.empty())
        std::cerr << snapshot(final).dump() << std::endl;
    return final.error.empty() ? 0 : 2;
}
