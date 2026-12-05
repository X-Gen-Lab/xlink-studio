#pragma once
#include "studio/host.hpp"
#include "studio/runtime/clock.hpp"
#include <map>

namespace studio {
using OperationId = uint64_t;
enum class TransactionState { Admitted, WaitingFeedback, Settled, Timeout, Cancelled, Failed };
enum class RemoteOutcome { Unknown, ReportedSuccess, ReportedFailure };
struct TransactionChange {
    OperationId operation{};
    TransactionState state{};
    MonoTime us{};
    bool forgotten{};
};
struct TransactionChanges {
    uint64_t cursor{};
    bool gap{};
    std::vector<TransactionChange> entries;
    Json json() const;
};
struct TransactionSnapshot {
    OperationId operation{};
    uint64_t session{}, message{};
    uint32_t service{};
    InterfaceId interface{};
    Address source, target;
    std::string revision;
    uint64_t link_generation{}, mapping_generation{};
    std::pair<uint16_t, uint16_t> request_schema;
    std::optional<std::pair<uint16_t, uint16_t>> response_schema;
    MonoTime admitted{}, deadline{}, finished{};
    std::optional<uint64_t> transaction, feedback_record;
    std::vector<MonoTime> attempts;
    TransactionState state{TransactionState::Admitted};
    RemoteOutcome remote{RemoteOutcome::Unknown};
    std::string completion, operation_key, status;
    std::optional<uint8_t> code;
    Bytes request, response;
    std::optional<Frame> feedback_frame;
    bool terminal() const {
        return state != TransactionState::Admitted && state != TransactionState::WaitingFeedback;
    }
    Json json() const;
};
struct BusinessReply {
    uint8_t code{};
    Bytes payload;
};
// A bounded owner callback. nullopt is backpressure with no side effects.
// Successful RPC results are copied and resolved after the SDK callback returns.
using BusinessHandler = std::function<std::optional<BusinessReply>(std::span<const uint8_t>)>;
struct TransactionActivation {
    Path generation_store;
    std::string isolation_reference;
    std::map<uint32_t, BusinessHandler> handlers;
};
Bytes encode_fields(const Schema&, const Json& raw_integer_fields);
MonoTime transaction_now();
Path default_generation_store();
} // namespace studio
