#pragma once
#include "studio/services/stream.hpp"
#include "studio/services/transaction.hpp"
#include <variant>

namespace studio {
enum class OperationKind { Rpc, Event, Stream };
struct OperationView {
    std::variant<TransactionSnapshot, TransferSnapshot> snapshot;
    std::string deployment;
    OperationKind kind() const;
    Json json() const;
};
} // namespace studio
