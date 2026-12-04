#include "studio/runtime/transport_port.hpp"
#include <deque>
#include <mutex>
#include <xlink/bindings/can/frame.h>

namespace studio {
namespace {
struct VirtualLink {
    struct Receiver {
        std::deque<Frame> frames;
        bool open{true};
        std::function<void()> wake;
    };
    explicit VirtualLink(size_t queue_capacity) : capacity(queue_capacity) {}
    const size_t capacity;
    std::mutex guard;
    Receiver receivers[2];
};

class VirtualPort final : public ITransportPort {
    std::shared_ptr<VirtualLink> link_;
    PortConfig config_;
    size_t index_;

  public:
    VirtualPort(std::shared_ptr<VirtualLink> link, PortConfig config, size_t index)
        : link_(std::move(link)), config_(std::move(config)), index_(index) {}
    ~VirtualPort() override {
        stopIngress();
    }
    PortCapabilities capabilities() const override {
        return {};
    }
    SubmitResult submit(const Frame& input, TxTicket ticket, MonoTime now,
                        MonoTime deadline) override {
        if (config_.mode != PortMode::Participant)
            return {ticket, SubmitStatus::Denied};
        if (now >= deadline)
            return {ticket, SubmitStatus::Expired};
        xlink_transport_frame_t frame{
            input.can, input.data.data(), input.size,
            uint8_t(XLINK_TRANSPORT_EXTENDED | ((input.flags & FD) ? XLINK_TRANSPORT_FD : 0))};
        if (input.media.index() || (input.flags & (RTR | Error | Gap | Tick)) ||
            !xlink_transport_frame_valid(&frame, input.flags & FD ? 64 : 8))
            return {ticket, SubmitStatus::Failed};
        std::lock_guard lock(link_->guard);
        if (!link_->receivers[index_].open)
            return {ticket, SubmitStatus::Denied};
        auto& peer = link_->receivers[1 - index_];
        if (!peer.open)
            return {ticket, SubmitStatus::Failed};
        if (peer.frames.size() >= link_->capacity)
            return {ticket, SubmitStatus::Busy};
        peer.frames.push_back(input);
        if (peer.wake)
            peer.wake();
        return {ticket, SubmitStatus::DriverAccepted};
    }
    void poll(const EmitFrame& emit, MonoTime now, size_t budget) override {
        auto& receiver = link_->receivers[index_];
        while (budget--) {
            Frame frame;
            {
                std::lock_guard lock(link_->guard);
                if (!receiver.open || receiver.frames.empty())
                    return;
                frame = std::move(receiver.frames.front());
                receiver.frames.pop_front();
                auto& peer = link_->receivers[1 - index_];
                if (peer.wake)
                    peer.wake();
            }
            frame.us = now;
            frame.ingress = config_.ingress;
            if (!emit(frame))
                return;
        }
    }
    bool writable() const override {
        std::lock_guard lock(link_->guard);
        const auto& peer = link_->receivers[1 - index_];
        return !peer.open || peer.frames.size() < link_->capacity;
    }
    void setWake(std::function<void()> wake) override {
        std::lock_guard lock(link_->guard);
        link_->receivers[index_].wake = std::move(wake);
    }
    void stopIngress() override {
        std::lock_guard lock(link_->guard);
        auto& receiver = link_->receivers[index_];
        receiver.open = false;
        receiver.frames.clear();
        receiver.wake = {};
        auto& peer = link_->receivers[1 - index_];
        if (peer.wake)
            peer.wake();
    }
    DrainStatus drain() override {
        return DrainStatus::Drained;
    }
    void close() override {
        stopIngress();
    }
};
} // namespace

VirtualPortPair make_virtual_can_pair(PortConfig first, PortConfig second, size_t queue_capacity) {
    if (!queue_capacity || queue_capacity > 8192)
        throw std::invalid_argument("invalid virtual CAN queue capacity");
    auto link = std::make_shared<VirtualLink>(queue_capacity);
    return {std::make_unique<VirtualPort>(link, std::move(first), 0),
            std::make_unique<VirtualPort>(link, std::move(second), 1)};
}
} // namespace studio
