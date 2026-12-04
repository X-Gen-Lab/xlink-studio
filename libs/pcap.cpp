#include "studio/host.hpp"
#include <fstream>
#include <map>
namespace studio {
namespace {
void integer(Bytes& into, uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; i++)
        into.push_back(uint8_t(value >> (8 * i)));
}
void pad(Bytes& data) {
    while (data.size() % 4)
        data.push_back(0);
}
void option(Bytes& body, uint16_t id, const Bytes& data) {
    integer(body, id, 2);
    integer(body, data.size(), 2);
    body.insert(body.end(), data.begin(), data.end());
    pad(body);
}
void option(Bytes& body, uint16_t id, const std::string& s) {
    option(body, id, Bytes(s.begin(), s.end()));
}
void block(std::ostream& out, uint32_t type, Bytes body) {
    pad(body);
    const uint32_t length = uint32_t(body.size() + 12);
    Bytes head;
    integer(head, type, 4);
    integer(head, length, 4);
    out.write(reinterpret_cast<const char*>(head.data()), head.size());
    out.write(reinterpret_cast<const char*>(body.data()), body.size());
    out.write(reinterpret_cast<const char*>(head.data() + 4), 4);
}
} // namespace
CaptureInfo export_pcapng(const Path& session, std::ostream& out) {
    Replay replay(session);
    Bytes section;
    integer(section, 0x1a2b3c4d, 4);
    integer(section, 1, 2);
    integer(section, 0, 2);
    integer(section, UINT64_MAX, 8);
    option(section, 4, std::string("XLink Studio"));
    integer(section, 0, 4);
    block(out, 0x0a0d0d0a, section);
    struct InterfaceStats {
        uint32_t index{};
        uint64_t lost{}, last_us{};
    };
    std::map<InterfaceId, InterfaceStats> interfaces;
    const auto& deployment = replay.deployment();
    for (const auto& entry : deployment.interfaces) {
        auto index = static_cast<uint32_t>(interfaces.size());
        interfaces.emplace(entry.id, InterfaceStats{index});
        Bytes iface;
        integer(iface, 227, 2);
        integer(iface, 0, 2);
        integer(iface, 72, 4);
        auto name = deployment.link(entry.id).name;
        if (!deployment.legacy_input)
            name += " / " + std::to_string(entry.id);
        option(iface, 2, name);
        option(iface, 3,
               std::string("Relative microseconds since session origin. UTC is unknown."));
        option(iface, 9, Bytes{6});
        integer(iface, 0, 4);
        block(out, 1, iface);
    }
    while (auto next = replay.next()) {
        const Frame& f = *next;
        if (f.flags & Tick)
            continue;
        auto& iface = interfaces.at(deployment.resolve(f.ingress).interface);
        iface.last_us = f.us;
        if (f.flags & Gap)
            iface.lost += f.lost;
        if (f.media.index())
            throw std::invalid_argument("SocketCAN PCAPNG export requires a CAN recording");
        if (f.flags & (Tick | Gap | LocalTx))
            continue;
        Bytes packet;
        uint32_t id = f.can;
        if (f.flags & Extended)
            id |= 0x80000000U;
        if (f.flags & RTR)
            id |= 0x40000000U;
        if (f.flags & Error)
            id |= 0x20000000U;
        for (int shift = 24; shift >= 0; shift -= 8)
            packet.push_back(uint8_t(id >> shift));
        packet.push_back(f.flags & RTR ? std::min<uint8_t>(8, f.dlc) : f.size);
        packet.push_back(
            f.flags & FD ? uint8_t(4 | ((f.flags & BRS) ? 1 : 0) | ((f.flags & ESI) ? 2 : 0)) : 0);
        packet.push_back(0);
        packet.push_back(!(f.flags & FD) && f.dlc > 8 ? f.dlc : 0);
        packet.insert(packet.end(), f.data.begin(), f.data.begin() + f.size);
        packet.resize(f.flags & FD ? 72 : 16);
        Bytes b;
        integer(b, iface.index, 4);
        integer(b, f.us >> 32, 4);
        integer(b, f.us, 4);
        integer(b, packet.size(), 4);
        integer(b, packet.size(), 4);
        b.insert(b.end(), packet.begin(), packet.end());
        option(b, 1, std::string("XCAP record ") + std::to_string(f.id));
        integer(b, 0, 4);
        block(out, 6, b);
    }
    for (auto& [id, iface] : interfaces) {
        Bytes stats;
        integer(stats, iface.index, 4);
        integer(stats, iface.last_us >> 32, 4);
        integer(stats, iface.last_us, 4);
        Bytes lost;
        integer(lost, iface.lost, 8);
        option(stats, 5, lost);
        integer(stats, 0, 4);
        block(out, 5, stats);
    }
    if (!out)
        throw std::runtime_error("write PCAPNG");
    return replay.info();
}
} // namespace studio
