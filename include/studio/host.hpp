#pragma once
#include "studio/domain/identity.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>
namespace studio {
using Json = nlohmann::json;
using Path = std::filesystem::path;
using Bytes = std::vector<uint8_t>;
enum FrameFlag : uint16_t {
    Extended = 1,
    FD = 2,
    RTR = 4,
    Error = 8,
    BRS = 16,
    ESI = 32,
    LocalTx = 64,
    Gap = 128,
    Tick = 256,
    LocalEcho = 512
};
struct StreamChunk {
    Bytes bytes;
};
struct Datagram {
    Bytes bytes;
    std::string sender;
    uint16_t port{};
};
struct Frame {
    uint64_t id{}, us{};
    uint32_t can{}, lost{};
    uint16_t flags{Extended};
    uint8_t dlc{}, size{};
    std::array<uint8_t, 64> data{};
    std::variant<std::monostate, StreamChunk, Datagram> media;
    IngressIdentity ingress;
    std::span<const uint8_t> bytes() const {
        if (auto s = std::get_if<StreamChunk>(&media))
            return s->bytes;
        if (auto d = std::get_if<Datagram>(&media))
            return d->bytes;
        return {data.data(), size};
    }
};
struct Field {
    std::string name, type, unit;
    uint16_t offset{};
    double scale{1};
};
struct Schema {
    uint16_t id{}, version{}, size{};
    std::string name;
    std::vector<Field> fields;
    std::string digest;
};
struct Flow {
    uint32_t id{};
    std::string kind;
    uint16_t schema{}, version{};
    Address source, destination;
};
struct ChannelBinding {
    uint32_t flow{}, can{};
    InterfaceId interface{};
    uint64_t generation{};
    std::string mode;
};
struct Link {
    LinkId id{};
    std::string name;
    uint64_t generation{};
};
struct Interface {
    InterfaceId id{};
    LinkId link{};
};
struct LogicalNode {
    uint16_t domain{}, id{};
    uint64_t generation{};
    std::vector<uint16_t> endpoints;
};
struct DeviceRuntime {
    std::string name;
    std::vector<InterfaceId> interfaces;
    std::vector<LogicalNode> nodes;
};
struct Device {
    std::string name, uid;
    std::vector<DeviceRuntime> runtimes;
};
struct ReliableService {
    uint32_t id{}, forward_can{}, feedback_can{};
    std::string name, kind, mode, ack;
    InterfaceId interface{};
    uint64_t mapping{};
    Address source, target;
    std::pair<uint16_t, uint16_t> request_schema{}, response_schema{};
    uint32_t retry_us{}, retry_span_us{}, residence_us{}, silence_us{}, hold_us{}, period_us{};
    uint8_t slots{}, attempts{};
    uint16_t max_block{};
    uint32_t window{}, initial_credit{}, idle_us{};
};
struct NetworkPlan;
struct Deployment {
    std::shared_ptr<const NetworkPlan> network;
    Json document;
    std::string revision;
    std::vector<Schema> schemas;
    std::vector<Flow> flows;
    std::vector<Device> devices;
    std::vector<ChannelBinding> bindings;
    std::vector<Link> links;
    std::vector<Interface> interfaces;
    std::vector<ReliableService> services;
    const ReliableService& service(uint32_t id) const;
    const Schema& schema(std::pair<uint16_t, uint16_t>) const;
    bool legacy_input{};
    const Schema* schema(const Flow&) const;
    const Flow& flow(uint32_t) const;
    const Link& link(InterfaceId) const;
    IngressIdentity ingress(InterfaceId) const;
    IngressIdentity resolve(IngressIdentity) const;
    std::string link_label() const;
    static Deployment parse(const Json&);
    static Deployment example();
    static Deployment load(const Path&);
};
class DeploymentSnapshot {
  public:
    explicit DeploymentSnapshot(Deployment deployment)
        : deployment_(std::make_shared<const Deployment>(std::move(deployment))) {}
    const Deployment& get() const {
        return *deployment_;
    }

  private:
    std::shared_ptr<const Deployment> deployment_;
};
std::string content_digest(const Json&);
Json read_json(const Path&);
std::string hex(const uint8_t*, size_t);
Bytes unhex(const std::string&, size_t max_bytes = 64);
uint32_t number(const std::string&);
uint8_t dlc_for_size(size_t);
std::string status_name(int);
Json budget(const Json&);
enum class EvidenceOrigin { RawObservation, LocalDriver, LocalProtocolRuntime };

struct Evidence {
    EvidenceOrigin origin{EvidenceOrigin::RawObservation};
    std::optional<ChannelIdentity> channel;
    std::vector<RecordRef> raw_records;
};

struct Observation {
    Frame raw;
    std::string state;
    Json detail = Json::object();
    Evidence evidence;
    Json json() const;
};
class Engine {
  public:
    explicit Engine(Deployment);
    ~Engine();
    Engine(const Engine&) = delete;
    Observation ingest(const Frame&);
    std::vector<Observation> advance(uint64_t);
    const Deployment& deployment() const;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
struct Simulation {
    uint32_t count{1}, seed{1}, period_us{10000};
    std::string fault{"none"};
};
using EmitFrame = std::function<bool(const Frame&)>;
void simulate(const Deployment&, const Simulation&, const EmitFrame&);
struct CaptureInfo {
    uint64_t frames{}, blocks{}, gaps{};
    bool complete{};
};
Json analyze(const Path&);
Json upstream_idl(const Deployment&, uint32_t flow, const std::string& name);
CaptureInfo export_pcapng(const Path&, std::ostream&);
class Recorder {
  public:
    Recorder(const Path&, const Deployment&, std::string source);
    ~Recorder();
    void append(Frame);
    void finish();

  private:
    struct State;
    std::unique_ptr<State> state_;
};
class Replay {
  public:
    explicit Replay(const Path&);
    friend std::optional<Frame> archive_frame(const Path&, uint64_t);
    ~Replay();
    const Deployment& deployment() const;
    std::optional<Frame> next();
    const CaptureInfo& info() const;
    const std::string& source() const;
    const std::string& session_identity() const;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
using Observe = std::function<void(const Observation&)>;
class Session {
  public:
    Session(Deployment, Observe, Recorder* = nullptr);
    void process(Frame);
    void advance(uint64_t);
    uint64_t count() const {
        return id_;
    }

  private:
    Engine engine_;
    Observe observe_;
    Recorder* recorder_;
    uint64_t id_{};
};
#ifdef STUDIO_SOCKETCAN
void listen_can(const std::string&, uint32_t seconds, const EmitFrame&,
                const std::function<bool()>& stop, const std::function<void()>& ready = {});
void send_can(const std::string&, const Frame&);
#endif
} // namespace studio
