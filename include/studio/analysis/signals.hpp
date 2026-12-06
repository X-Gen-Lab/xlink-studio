#pragma once
#include "studio/host.hpp"
#include <deque>
#include <map>
namespace studio {
struct SignalKey {
    InterfaceId interface{};
    uint32_t flow{};
    std::string field;
    auto operator<=>(const SignalKey&) const = default;
};
struct SignalSample {
    uint64_t us;
    double y;
    bool gap;
};
class SignalStore {
    struct Track {
        std::string unit;
        std::deque<SignalSample> samples;
        bool gap{};
    };
    std::map<SignalKey, Track> tracks_;
    std::deque<SignalKey> order_;
    size_t capacity_;

  public:
    explicit SignalStore(size_t capacity = 128000) : capacity_(capacity) {
        if (!capacity)
            throw std::invalid_argument("Signal capacity must be positive");
    }
    void gap(InterfaceId interface = 0);
    void append(const Observation&);
    void clear() {
        tracks_.clear();
        order_.clear();
    }
    std::vector<SignalSample> recent(const SignalKey&, uint64_t history_us, size_t limit) const;
    std::string unit(const SignalKey&) const;
};
} // namespace studio
