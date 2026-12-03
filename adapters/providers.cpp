#include "studio/providers.hpp"
#include <stdexcept>
namespace studio {
#ifdef STUDIO_QT_IO
void acquire_qt(const std::string&, uint32_t, const EmitFrame&, const std::function<bool()>&);
#endif
const std::vector<ProviderCapabilities>& providers() {
    static const std::vector<ProviderCapabilities> list = {
        {"virtual", "CAN frame", true, false, false, false},
        {"replay", "recorded media", true, false, false, false},
#ifdef STUDIO_SOCKETCAN
        {"socketcan", "CAN frame", true, true, false, false},
#endif
#ifdef STUDIO_QT_IO
        {"udp", "datagram"},
        {"tcp", "byte stream"},
        {"uart", "byte stream"},
#endif
    };
    return list;
}
void acquire(const std::string& source, uint32_t seconds, const EmitFrame& deliver,
             const std::function<bool()>& stop) {
#ifdef STUDIO_QT_IO
    if (source.starts_with("udp://") || source.starts_with("tcp://") ||
        source.starts_with("uart://")) {
        acquire_qt(source, seconds, deliver, stop);
        return;
    }
#endif
#ifdef STUDIO_SOCKETCAN
    listen_can(source, seconds, deliver, stop);
#else
    throw std::invalid_argument("no installed transport for " + source);
#endif
}
} // namespace studio
