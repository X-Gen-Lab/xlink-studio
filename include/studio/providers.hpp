#pragma once
#include "studio/host.hpp"
namespace studio {
struct ProviderCapabilities {
    std::string name, geometry;
    bool can_fd{}, raw_send{}, hardware_timestamp{}, confirmed_listen_only{};
};
const std::vector<ProviderCapabilities>& providers();
void acquire(const std::string& source, uint32_t seconds, const EmitFrame&,
             const std::function<bool()>& stop);
} // namespace studio
