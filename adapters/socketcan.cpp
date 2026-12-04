#include "studio/runtime/transport_port.hpp"
#include <cerrno>
#include <chrono>
#include <cstring>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>
#include <xlink/ports/linux/socketcan.h>
namespace studio {
namespace {
void system_failure(const char* text) {
    throw std::system_error(errno, std::generic_category(), text);
}
class Socket {
  public:
    int fd{-1};
    explicit Socket(const std::string& name) {
        auto index = if_nametoindex(name.c_str());
        if (!index)
            system_failure("find CAN interface");
        fd = socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, CAN_RAW);
        if (fd < 0)
            system_failure("open CAN socket");
        int enabled = 1;
        can_err_mask_t mask = CAN_ERR_MASK;
        sockaddr_can addr{};
        addr.can_family = AF_CAN;
        addr.can_ifindex = index;
        if (setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &enabled, sizeof(enabled)) ||
            setsockopt(fd, SOL_CAN_RAW, CAN_RAW_ERR_FILTER, &mask, sizeof(mask)) ||
            setsockopt(fd, SOL_SOCKET, SO_RXQ_OVFL, &enabled, sizeof(enabled)) ||
            bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) {
            int err = errno;
            close(fd);
            throw std::system_error(err, std::generic_category(), "configure CAN socket");
        }
    }
    ~Socket() {
        close(fd);
    }
};
class SocketCanPort final : public ITransportPort {
    PortConfig config_;
    std::unique_ptr<Socket> socket_;
    uint32_t drops_{};
    bool ingesting_{true};

  public:
    explicit SocketCanPort(PortConfig config)
        : config_(std::move(config)), socket_(std::make_unique<Socket>(config_.source)) {}
    PortCapabilities capabilities() const override {
        return {};
    }
    SubmitResult submit(const Frame& f, TxTicket ticket, MonoTime now, MonoTime deadline) override {
        if (!socket_ || !ingesting_ || config_.mode != PortMode::Participant)
            return {ticket, SubmitStatus::Denied};
        if (now >= deadline)
            return {ticket, SubmitStatus::Expired};
        auto flags = uint8_t(XLINK_TRANSPORT_EXTENDED | ((f.flags & FD) ? XLINK_TRANSPORT_FD : 0));
        xlink_transport_frame_t frame{f.can, f.data.data(), f.size, flags};
        auto mtu = f.flags & FD ? 64 : 8;
        if ((f.flags & (RTR | Error | Gap | Tick)) || f.media.index() ||
            !xlink_transport_frame_valid(&frame, mtu))
            return {ticket, SubmitStatus::Failed};
        auto rc = xlink_transport_socketcan_offer(&socket_->fd, &frame, {});
        if (rc == XLINK_TRANSPORT_COPIED)
            return {ticket, SubmitStatus::DriverAccepted};
        return {ticket, rc == XLINK_TRANSPORT_BUSY ? SubmitStatus::Busy : SubmitStatus::Failed};
    }
    void poll(const EmitFrame& emit, MonoTime now, size_t budget) override {
        if (!socket_ || !ingesting_)
            return;
        while (budget-- && read(emit, now)) {
        }
    }
    int descriptor() const override {
        return socket_ ? socket_->fd : -1;
    }
    bool writable() const override {
        pollfd fd{descriptor(), POLLOUT, 0};
        return ::poll(&fd, 1, 0) > 0 && (fd.revents & POLLOUT);
    }
    bool wait_readable() {
        pollfd fd{socket_->fd, POLLIN, 0};
        int ready;
        do {
            ready = ::poll(&fd, 1, 50);
        } while (ready < 0 && errno == EINTR);
        if (ready < 0)
            system_failure("poll CAN");
        return ready > 0;
    }
    void stopIngress() override {
        ingesting_ = false;
    }
    DrainStatus drain() override {
        return DrainStatus::Drained;
    }
    void close() override {
        ingesting_ = false;
        socket_.reset();
    }

  private:
    bool read(const EmitFrame& emit, MonoTime now) {
        pollfd fd{socket_->fd, POLLIN, 0};
        auto ready = ::poll(&fd, 1, 0);
        if (ready < 0 && errno != EINTR)
            system_failure("poll CAN");
        if (ready <= 0)
            return false;
        if (fd.revents & (POLLERR | POLLHUP | POLLNVAL))
            throw std::runtime_error("CAN interface disconnected");
        Frame f;
        f.us = now;
        f.ingress = config_.ingress;
        canfd_frame native{};
        iovec vec{&native, sizeof(native)};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(uint32_t))]{};
        msghdr msg{};
        msg.msg_iov = &vec;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);
        auto n = recvmsg(socket_->fd, &msg, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return false;
        if (n < 0)
            system_failure("receive CAN");
        if ((n != CAN_MTU && n != CANFD_MTU) || native.len > (n == CAN_MTU ? 8 : 64))
            throw std::runtime_error("invalid native CAN record");
        for (auto h = CMSG_FIRSTHDR(&msg); h; h = CMSG_NXTHDR(&msg, h))
            if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SO_RXQ_OVFL &&
                h->cmsg_len >= CMSG_LEN(sizeof(uint32_t))) {
                uint32_t total;
                std::memcpy(&total, CMSG_DATA(h), sizeof(total));
                if (total != drops_) {
                    Frame gap;
                    gap.flags = Gap;
                    gap.us = f.us;
                    gap.lost = total - drops_;
                    gap.ingress = f.ingress;
                    drops_ = total;
                    if (!emit(gap))
                        return false;
                }
            }
        f.can = native.can_id & CAN_EFF_MASK;
        f.flags = (msg.msg_flags & MSG_DONTROUTE) ? LocalEcho : 0;
        if (native.can_id & CAN_EFF_FLAG)
            f.flags |= Extended;
        if (native.can_id & CAN_RTR_FLAG)
            f.flags |= RTR;
        if (native.can_id & CAN_ERR_FLAG)
            f.flags |= Error;
        if (n == CANFD_MTU) {
            f.flags |= FD;
            if (native.flags & CANFD_BRS)
                f.flags |= BRS;
            if (native.flags & CANFD_ESI)
                f.flags |= ESI;
        }
        f.dlc = dlc_for_size(native.len);
        if (n == CAN_MTU && native.len == 8 && native.__res1 >= 9 && native.__res1 <= 15)
            f.dlc = native.__res1;
        f.size = f.flags & RTR ? 0 : native.len;
        std::copy_n(native.data, f.size, f.data.begin());
        return emit(f);
    }
};
} // namespace

std::unique_ptr<ITransportPort> open_socketcan_port(const PortConfig& config) {
    return std::make_unique<SocketCanPort>(config);
}
void listen_can(const std::string& name, uint32_t seconds, const EmitFrame& emit,
                const std::function<bool()>& stop, const std::function<void()>& ready) {
    SocketCanPort port({name, {}, PortMode::Observer});
    using Clock = std::chrono::steady_clock;
    auto start = Clock::now();
    if (ready)
        ready();
    bool keep_running = true;
    auto elapsed = [&] {
        return uint64_t(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
    };
    auto output = [&](const Frame& f) {
        keep_running = emit(f);
        return keep_running;
    };
    while (keep_running && !stop() && (!seconds || elapsed() < uint64_t(seconds) * 1000000)) {
        if (port.wait_readable()) {
            port.poll(output, elapsed(), 1);
        } else {
            Frame tick;
            tick.us = elapsed();
            tick.flags = Tick;
            output(tick);
        }
    }
    port.stopIngress();
    port.close();
}
void send_can(const std::string& name, const Frame& f) {
    auto port = open_socketcan_port({name, {}, PortMode::Participant});
    auto result = port->submit(f, {1, 1}, 0, 1);
    port->stopIngress();
    port->close();
    if (result.status != SubmitStatus::DriverAccepted)
        throw std::runtime_error(result.status == SubmitStatus::Busy
                                     ? "driver busy; nothing submitted"
                                     : "CAN submission failed");
}
} // namespace studio
