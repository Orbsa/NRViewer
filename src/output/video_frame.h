#pragma once

#include <cstdint>
#include <vector>

namespace nrviewer {

struct VideoFrame {
    std::vector<std::uint8_t> bytes;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::uint32_t fourcc = 0;
    bool hdr = false;
    bool limited = true;
    double timestamp = 0.0;
    std::uint64_t sequence = 0;
};

}  // namespace nrviewer
