#include "../libs/stream_store.hpp"
#include "studio/runtime/session.hpp"
#include <atomic>
#include <fstream>
#include <iostream>
#include <sqlite3.h>
#include <thread>
#include <xlink/bindings/can/frame.h>
#include <xlink/codec/canonical.h>
using namespace studio;
using namespace std::chrono_literals;
namespace {
void require(bool ok, const char* msg) {
    if (!ok)
        throw std::runtime_error(msg);
}
void eventually(auto fn) {
    auto until = std::chrono::steady_clock::now() + 8s;
    while (!fn()) {
        require(std::chrono::steady_clock::now() < until, "stream progress timed out");
        std::this_thread::sleep_for(2ms);
    }
}
void refused(auto fn) {
    try {
        fn();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("expected refusal");
}
struct Faults {
    std::atomic<unsigned> data{}, fin{}, data_ack_loss{}, fin_ack_loss{}, hole{};
};
// Capture complete SDK records on the isolated virtual wire. Drop a complete feedback
// transmission; the actual SDK sender must retry the same block or FIN.
class Wire final : public ITransportPort {
    std::unique_ptr<ITransportPort> inner_;
    Faults& faults_;
    bool inject_;
    Bytes assembly_;
    std::vector<Frame> parts_;

  public:
    Wire(std::unique_ptr<ITransportPort> p, Faults& faults, bool inject)
        : inner_(std::move(p)), faults_(faults), inject_(inject) {}
    PortCapabilities capabilities() const override {
        return inner_->capabilities();
    }
    void poll(const EmitFrame& emit, MonoTime now, size_t budget) override {
        inner_->poll(emit, now, budget);
    }
    void setWake(std::function<void()> w) override {
        inner_->setWake(std::move(w));
    }
    bool writable() const override {
        return inner_->writable();
    }
    void stopIngress() override {
        inner_->stopIngress();
    }
    DrainStatus drain() override {
        return inner_->drain();
    }
    void close() override {
        inner_->close();
    }
    SubmitResult submit(const Frame& f, TxTicket ticket, MonoTime now, MonoTime deadline) override {
        auto mtu = (f.flags & FD) ? 64 : 8;
        xlink_transport_segment_t part{};
        require(xlink_transport_segment_decode(
                    mtu, f.data.data(), f.size,
                    (f.data[0] & XLINK_TRANSPORT_FIRST) ? 0 : assembly_.size(), &part) == XLINK_OK,
                "SDK segment fixture");
        if (part.first) {
            assembly_.resize(part.total);
            parts_.clear();
        }
        std::copy_n(part.data, part.size, assembly_.begin() + part.offset);
        parts_.push_back(f);
        if (!part.last)
            return {ticket, SubmitStatus::DriverAccepted};
        xlink_canonical_record_t r{};
        require(xlink_canonical_decode(assembly_.data(), assembly_.size(), &r) == XLINK_OK,
                "SDK canonical fixture");
        if (r.code == XLINK_CANONICAL_STREAM_DATA) {
            ++faults_.data;
            if (inject_ && !faults_.hole) {
                ++faults_.hole;
                r.identity.stream.offset += r.payload_size;
                Bytes wrong(assembly_.size());
                size_t size{};
                require(xlink_canonical_encode(&r, wrong.data(), wrong.size(), &size) == XLINK_OK,
                        "encode logical hole");
                uint16_t off = 0, next = 0;
                for (auto& piece : parts_) {
                    require(xlink_transport_segment_encode(mtu, part.transfer_id, wrong.data(),
                                                           size, off, piece.data.data(), mtu,
                                                           &piece.size, &next) == XLINK_OK,
                            "segment logical hole");
                    off = next;
                }
            }
        }
        if (r.code == XLINK_CANONICAL_STREAM_FIN)
            ++faults_.fin;
        if (inject_ && r.code == XLINK_CANONICAL_STREAM_ACK && r.identity.stream.offset &&
            !faults_.data_ack_loss) {
            ++faults_.data_ack_loss;
            return {ticket, SubmitStatus::DriverAccepted};
        }
        if (inject_ && r.code == XLINK_CANONICAL_STREAM_FIN_ACK && !faults_.fin_ack_loss) {
            ++faults_.fin_ack_loss;
            return {ticket, SubmitStatus::DriverAccepted};
        }
        for (auto& piece : parts_)
            require(inner_->submit(piece, ticket, now, deadline).status ==
                        SubmitStatus::DriverAccepted,
                    "virtual wire full");
        return {ticket, SubmitStatus::DriverAccepted};
    }
};
void recovery_contract(const Path& tmp) {
    std::filesystem::create_directories(tmp);
    auto path = tmp / "object";
    std::ofstream(path, std::ios::binary) << std::string(512, 'a');
    TransferRequest tx{describe_object(path, "log"), path, tmp / "sender.db", "authorized"};
    auto rx = tx;
    rx.source_file.clear();
    rx.manifest = tmp / "receiver.db";
    rx.incoming_stream = 42;
    Json meta = {{"transfer_id", 1},
                 {"session", 2},
                 {"source", Json::array({1, 2, 3, 4})},
                 {"target", Json::array({1, 5, 6, 7})},
                 {"object", tx.object.json()},
                 {"authorization_reference", tx.authorization_reference},
                 {"service", 200},
                 {"deployment_digest", "old"},
                 {"protocol_stream_id", 42},
                 {"role", "sender"}};
    {
        StreamStore sender;
        sender.prepare(tx, meta);
        sender.progress(400, "stopped");
    }
    auto recv = meta;
    recv["role"] = "receiver";
    {
        StreamStore receiver;
        receiver.prepare(rx, recv);
        receiver.append(0, Bytes(256, 'a'));
    }
    auto proof = query_receiver_checkpoint(rx.manifest);
    tx.recovery = [proof] { return proof; };
    meta["source"][3] = 5;
    meta["target"][3] = 8;
    meta["protocol_stream_id"] = 43;
    meta["deployment_digest"] = "new";
    for (const char* change :
         {"hash", "type", "source", "generation", "auth", "stream", "prefix"}) {
        auto candidate = meta;
        auto request = tx;
        if (std::string(change) == "hash") {
            candidate["object"]["sha256"] = std::string(64, '0');
            request.object.sha256 = std::string(64, '0');
        }
        if (std::string(change) == "type") {
            candidate["object"]["type"] = "other";
            request.object.type = "other";
        }
        if (std::string(change) == "source")
            candidate["source"][1] = 9;
        if (std::string(change) == "generation") {
            candidate["source"][3] = 4;
            candidate["target"][3] = 7;
        }
        if (std::string(change) == "auth")
            candidate["authorization_reference"] = "different";
        if (std::string(change) == "stream")
            candidate["protocol_stream_id"] = 42;
        if (std::string(change) == "prefix") {
            auto changed = proof;
            changed["prefix_sha256"] = std::string(64, '0');
            request.recovery = [changed] { return changed; };
        }
        refused([&] {
            StreamStore store;
            store.prepare(request, candidate);
        });
        require(inspect_transfer_manifest(tx.manifest)["last_confirmed_offset"] == 400,
                "failed recovery replaced previous manifest");
    }
    {
        StreamStore recovered;
        require(recovered.prepare(tx, meta) == 256,
                "used local confirmation instead of receiver durable prefix");
    }
    refused([&] { query_receiver_checkpoint(tx.manifest); });
    auto empty = tmp / "empty";
    std::ofstream(empty, std::ios::binary).close();
    require(describe_object(empty, "empty").sha256 ==
                "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            "empty object digest");
}

enum class Scenario { Loss, HashMismatch, CancelDuringWrite };

void run(const Deployment& d, const Path& tmp, Scenario scenario) {
    auto& s = d.service(200);
    auto in = d.ingress(s.interface);
    PortConfig a{"stream-test-a", in, PortMode::Participant, NodeIdentity::from(s.source)};
    PortConfig b{"stream-test-b", in, PortMode::Participant, NodeIdentity::from(s.target)};
    auto pair = make_virtual_can_pair(a, b, 1024);
    Faults faults;
    SessionManager manager(
        [&](const PortConfig& p) {
            return std::make_unique<Wire>(p.source == a.source ? std::move(pair.first)
                                                               : std::move(pair.second),
                                          faults, scenario == Scenario::Loss);
        },
        make_provider_wait);
    TransactionActivation active{tmp / "epochs.sqlite", "fresh virtual pair"};
    auto left = manager.open({DeploymentSnapshot(d), {a}, 16, 256, active});
    auto right = manager.open({DeploymentSnapshot(d), {b}, 16, 256, active});
    manager.start(left);
    manager.start(right);
    auto file = tmp / "test.data";
    std::ofstream(file, std::ios::binary) << std::string(512, 'x') << "yz";
    TransferRequest send{describe_object(file, "log"), file, tmp / "sender.db", "test-log"};
    auto tx = manager.startTransfer(left, s.id, send);
    auto initial = manager.transfer(left, tx);
    TransferRequest receive{send.object, {}, tmp / "recv.db", "test-log", initial.stream};
    if (scenario == Scenario::HashMismatch)
        receive.object.sha256 = std::string(64, '0');
    auto rx = manager.startTransfer(right, s.id, receive, false);
    auto sender = [&] { return manager.transfer(left, tx); };
    auto receiver = [&] { return manager.transfer(right, rx); };
    refused([&] { manager.startTransfer(left, s.id, send); });
    eventually([&] { return receiver().state == "active" && sender().state == "active"; });
    sqlite3* raw{};
    require(sqlite3_open((tmp / "recv.db").string().c_str(), &raw) == SQLITE_OK, "open test lock");
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> lock(raw, sqlite3_close);
    // This connection holds a writer reservation without changing any rows.
    // Roll it back to release the reservation without acquiring an exclusive commit lock.
    require(sqlite3_exec(raw, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK,
            "delay durable write");
    manager.grantTransfer(right, rx, 512);
    manager.grantTransfer(right, rx, 512);
    eventually([&] { return receiver().accepted == 128; });
    require(receiver().durable == 0, "uncommitted block counted as durable");
    if (scenario == Scenario::CancelDuringWrite) {
        manager.cancelTransfer(right, rx);
        eventually([&] { return receiver().state == "stopped"; });
        std::this_thread::sleep_for(std::chrono::microseconds(s.hold_us) + 50ms);
        require(!receiver().fin_ack && receiver().durable == 0, "cancellation fabricated evidence");
        require(sqlite3_exec(raw, "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK,
                "release delayed append");
        eventually([&] {
            auto manifest = inspect_transfer_manifest(receive.manifest);
            return manifest.value("local_outcome", std::string{}) == "stopped" &&
                   manifest.at("last_durable_offset") == 128;
        });
        receive.manifest = tmp / "next.db";
        ++*receive.incoming_stream;
        uint64_t next{};
        eventually([&] {
            try {
                next = manager.startTransfer(right, s.id, receive);
                return true;
            } catch (const std::runtime_error& e) {
                if (std::string_view(e.what()) != "bulk transfer reservation on link is occupied")
                    throw;
                return false;
            }
        });
        eventually([&] { return manager.transfer(right, next).state == "armed"; });
        require(receiver().durable == 128, "archived transfer lost durable evidence");
        manager.stop(left);
        manager.stop(right);
        return;
    }
    std::this_thread::sleep_for(120ms);
    require(sqlite3_exec(raw, "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK,
            "release test lock");
    eventually([&] { return sender().peer_confirmed == 512 && receiver().durable == 512; });
    manager.grantTransfer(right, rx, 514);
    if (scenario == Scenario::HashMismatch) {
        eventually([&] { return !receiver().error.empty(); });
        eventually([&] { return sender().state == "stopped"; });
        require(!receiver().verified && !sender().fin_ack, "invalid object reported complete");
        refused([&] { export_verified_object(receive.manifest, tmp / "invalid.bin"); });
    } else {
        eventually([&] { return sender().fin_ack && receiver().verified; });
        require(faults.hole == 1 && faults.data_ack_loss == 1 && faults.fin_ack_loss == 1 &&
                    faults.fin >= 2 && faults.data >= 7,
                "duplicates did not pass through SDK");
        require(receiver().durable == 514 && sender().peer_confirmed == 514 && !sender().durable,
                "incorrect evidence");
        auto out = tmp / "out.bin";
        export_verified_object(receive.manifest, out);
        require(describe_object(out, "log").sha256 == send.object.sha256, "output mismatch");
        refused([&] { export_verified_object(receive.manifest, out); });
    }
    manager.stop(left);
    manager.stop(right);
    require(manager.transfer(left, tx).fin_ack == (scenario == Scenario::Loss),
            "lost final operation snapshot");
}
} // namespace
int main(int argc, char** argv) {
    auto tmp = std::filesystem::temp_directory_path() /
               ("studio-s4-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        require(argc == 2, "pass stream deployment");
        auto d = Deployment::load(argv[1]);
        auto doc = d.document;
        doc["services"][0]["initial_credit"] = 0;
        doc["services"][0]["mode"] = "classic";
        d = Deployment::parse(doc);
        run(d, tmp / "loss", Scenario::Loss);
        run(d, tmp / "corrupt", Scenario::HashMismatch);
        doc["services"][0]["idle_us"] = 350000;
        doc["services"][0]["history_us"] = 500000;
        run(Deployment::parse(doc), tmp / "cancel", Scenario::CancelDuringWrite);
        recovery_contract(tmp / "recovery");
        refused([] {
            ObjectDescriptor::parse(Json{{"type", "log"},
                                         {"size", uint64_t(UINT32_MAX) + 1},
                                         {"sha256", std::string(64, '0')}});
        });
        std::filesystem::remove_all(tmp);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        std::filesystem::remove_all(tmp);
        return 1;
    }
}
