#include "studio/services/operation.hpp"

namespace studio {
OperationKind OperationView::kind() const {
    if (const auto* transaction = std::get_if<TransactionSnapshot>(&snapshot))
        return transaction->response_schema ? OperationKind::Rpc : OperationKind::Event;
    return OperationKind::Stream;
}
Json OperationView::json() const {
    const auto type = kind();
    auto proof = Json::array({"local_runtime"});
    auto row = Json{{"deployment", deployment},
                    {"kind", type == OperationKind::Rpc     ? "RPC"
                             : type == OperationKind::Event ? "EVENT"
                                                            : "Stream"}};
    if (const auto* transaction = std::get_if<TransactionSnapshot>(&snapshot)) {
        auto details = transaction->json();
        if (transaction->remote != RemoteOutcome::Unknown || transaction->feedback_record)
            proof.push_back("peer_reported");
        row.update(Json{{"id", transaction->operation},
                        {"session", transaction->session},
                        {"state", details.at("state")},
                        {"remote", details.at("remote")},
                        {"deadline_us", transaction->deadline},
                        {"evidence", std::move(details)}});
    } else {
        const auto& transfer = std::get<TransferSnapshot>(snapshot);
        if (transfer.peer_confirmed || transfer.fin_ack)
            proof.push_back("peer_reported");
        if (transfer.incoming && transfer.durable)
            proof.push_back("durable_storage");
        if (transfer.verified)
            proof.push_back("object_verification");
        row.update(Json{{"id", transfer.transfer},
                        {"session", transfer.session},
                        {"state", transfer.state},
                        {"remote", "unknown"},
                        {"deadline_us", nullptr},
                        {"evidence", transfer.json()}});
    }
    row["evidence_origins"] = std::move(proof);
    return row;
}
} // namespace studio
