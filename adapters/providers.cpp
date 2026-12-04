#include "studio/providers.hpp"
#include "studio/runtime/session.hpp"
#include <stdexcept>
namespace studio {
#ifdef STUDIO_QT_IO
void acquire_qtcan(const std::string&, uint32_t, const EmitFrame&, const std::function<bool()>&,
                   const std::function<void()>&);
std::string submit_qtcan(const std::string&, const Frame&);
void acquire_qt(const std::string&, uint32_t, const EmitFrame&, const std::function<bool()>&);
#endif
#ifdef STUDIO_SOCKETCAN
std::unique_ptr<ITransportPort> open_socketcan_port(const PortConfig&);
#endif
#ifdef STUDIO_QT_IO
std::unique_ptr<ITransportPort> open_qtcan_port(const PortConfig&);
#endif
#ifdef STUDIO_QT_IO
std::unique_ptr<IOwnerWait> make_qt_wait();
#endif
std::unique_ptr<IOwnerWait> make_provider_wait(const std::vector<PortConfig>& ports) {
#ifdef STUDIO_QT_IO
    for (const auto& port : ports)
        if (port.source.starts_with("qtcan://"))
            return make_qt_wait();
#endif
    return make_system_wait();
}
std::unique_ptr<ITransportPort> open_transport_port(const PortConfig& config) {
#ifdef STUDIO_QT_IO
    if (config.source.starts_with("qtcan://"))
        return open_qtcan_port(config);
#endif
#ifdef STUDIO_SOCKETCAN
    if (!config.source.empty() && config.source.find("://") == std::string::npos)
        return open_socketcan_port(config);
#endif
    throw std::invalid_argument("no bidirectional CAN port for " + config.source);
}
const std::vector<ProviderCapabilities>& providers() {
    static const std::vector<ProviderCapabilities> list = {
        {"virtual", "CAN frame", true, false, false, false},
        {"replay", "recorded media", true, false, false, false},
#ifdef STUDIO_SOCKETCAN
        {"socketcan", "CAN frame", true, true, false, false},
#endif
#ifdef STUDIO_QT_IO
        {"qtcan", "vendor CAN frame", true, true, false, false},
        {"udp", "datagram"},
        {"tcp", "byte stream"},
        {"uart", "byte stream"},
#endif
    };
    return list;
}
std::string submit_one(const std::string& source, const Frame& frame) {
#ifdef STUDIO_QT_IO
    if (source.starts_with("qtcan://"))
        return submit_qtcan(source, frame);
#endif
#ifdef STUDIO_SOCKETCAN
    send_can(source, frame);
    return "driver_accepted";
#else
    throw std::invalid_argument("no installed transmitter for " + source);
#endif
}
void acquire(const std::string& source, uint32_t seconds, const EmitFrame& deliver,
             const std::function<bool()>& stop, const std::function<void()>& ready) {
#ifdef STUDIO_QT_IO
    if (source.starts_with("qtcan://")) {
        acquire_qtcan(source, seconds, deliver, stop, ready);
        return;
    }
    if (source.starts_with("udp://") || source.starts_with("tcp://") ||
        source.starts_with("uart://")) {
        if (ready)
            throw std::invalid_argument("CAN readiness requires a CAN input");
        acquire_qt(source, seconds, deliver, stop);
        return;
    }
#endif
#ifdef STUDIO_SOCKETCAN
    listen_can(source, seconds, deliver, stop, ready);
#else
    throw std::invalid_argument("no installed transport for " + source);
#endif
}
} // namespace studio
