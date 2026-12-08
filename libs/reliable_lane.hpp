#pragma once
#include "application_runtime.hpp"
#include "stream_slot.hpp"
#include "studio/services/transaction.hpp"
#include <xlink/bindings/can/messaging.h>
#include <xlink/messaging/delivery.h>
namespace studio {
struct Transactions {
    std::map<OperationId, TransactionSnapshot> rows;
    std::array<TransactionChange, 256> changes{};
    uint64_t cursor{};
    std::function<void(const TransactionSnapshot&, bool)> on_change;
    void record(const TransactionSnapshot& row, bool forgotten = false) noexcept {
        changes[cursor % changes.size()] = {row.operation, row.state, steady_us(), forgotten};
        ++cursor;
        if (on_change)
            on_change(row, forgotten);
    }
    TransactionChanges since(uint64_t after) const {
        if (after > cursor)
            throw std::invalid_argument("transaction cursor ahead of session");
        TransactionChanges batch;
        batch.cursor = cursor;
        batch.gap = cursor - after > changes.size();
        if (batch.gap)
            after = cursor - changes.size();
        batch.entries.reserve(cursor - after);
        while (after < cursor) {
            batch.entries.push_back(changes[after % changes.size()]);
            ++after;
        }
        return batch;
    }
};
class ReliableLane {
    const ReliableService& service_;
    const std::string& revision_;
    const bool server_;
    ITransportPort& port_;
    TicketSource& tickets_;
    std::unique_ptr<StreamSlot> stream_;
    Transactions& book_; // owner only
    BusinessHandler handler_;
    std::function<void(FrameHandoff)> handoff_;
    IngressIdentity ingress_;
    NodeIdentity local_;
    uint16_t request_size_, response_size_;
    xlink_delivery_t delivery_{};
    mutable ApplicationRuntime runtime_;
    xlink_delivery_peer_t peer_{};
    xlink_delivery_binding_t binding_{};
    xlink_delivery_config_t config_{};
    std::vector<xlink_delivery_pending_t> pending_;
    std::vector<xlink_delivery_history_t> history_;
    std::vector<Bytes> requests_, responses_;
    xlink_transport_tx_t tx_{};
    xlink_transport_rx_t rx_{};
    xlink_transport_tx_lane_t tx_lane_{};
    xlink_transport_rx_lane_t rx_lane_{};
    xlink_transport_tx_slot_t tx_slot_{};
    xlink_transport_rx_slot_t rx_slot_{};
    xlink_transport_tx_config_t tx_cfg_{};
    xlink_transport_rx_config_t rx_cfg_{};
    xlink_messaging_can_tx_t output_{};
    xlink_messaging_can_rx_t input_{};
    Bytes copied_, scratch_, assembly_;
    std::array<uint8_t, 64> frame_{};
    std::vector<std::pair<xlink_delivery_token_t, BusinessReply>> results_;
    std::vector<std::pair<uint64_t, OperationId>> active_;
    auto active(uint64_t message) {
        return std::find_if(active_.begin(), active_.end(),
                            [&](const auto& entry) { return entry.first == message; });
    }
    MonoTime barrier_{}, ready_{}, tx_deadline_{}, retry_write_{};
    Frame feedback_frame_;
    const char* retirement_reason_{"peer_generation_changed"};
    uint64_t adoptions_{}, rejected_{}, history_busy_{}, denied_{};
    bool bound_{}, blocked_{}, retired_{};
    void bindWhenReady(MonoTime);
    static xlink_status_t send(void*, const xlink_canonical_record_t*, uint64_t) noexcept;
    static xlink_status_t accept(void*, const xlink_canonical_record_t*, uint64_t) noexcept;
    static xlink_transport_offer_t offer(void*, const xlink_transport_frame_t*,
                                         xlink_transport_ticket_t) noexcept;
    static xlink_status_t receive(void*, xlink_delivery_token_t, const uint8_t*, uint16_t) noexcept;
    static void complete(void*, xlink_delivery_token_t, xlink_status_t, uint8_t, const uint8_t*,
                         uint16_t);

  public:
    ReliableLane(const Deployment&, const ReliableService&, NodeIdentity, ITransportPort&,
                 TicketSource&, Transactions&, xlink_messaging_identity_t&, BusinessHandler,
                 std::function<void(FrameHandoff)>, StreamWorker* = nullptr);
    ~ReliableLane();
    ReliableLane(const ReliableLane&) = delete;
    StreamSlot& stream() {
        if (!stream_ || retired_)
            throw std::runtime_error("stream service unavailable");
        return *stream_;
    }
    bool canSubmit() const { return bound_ && !server_ && !retired_; }
    bool canTransfer() const { return bound_ && stream_ && !retired_; }
    void submit(OperationId, Bytes, MonoTime, std::string);
    void cancel(const TransactionSnapshot&);
    void feed(const Frame&);
    void step();
    std::optional<MonoTime> nextWake() const;
    bool waitingWritable() const;
    void retire(uint64_t newer_generation);
    Json stats() const;
};
} // namespace studio
