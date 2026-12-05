#pragma once
#include "studio/services/stream.hpp"
#include <fstream>

namespace studio {
class StreamStore {
    struct Data;
    std::unique_ptr<Data> data_;

  public:
    StreamStore();
    ~StreamStore();
    uint32_t prepare(const TransferRequest&, Json manifest);
    Bytes read(uint32_t offset, uint16_t count);
    void append(uint32_t offset, const Bytes&);
    void verify();
    void progress(std::optional<uint32_t> prefix, std::string state);
};
} // namespace studio
