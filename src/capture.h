#pragma once

#include <cstdint>
#include <string>

#include "config.h"

namespace nrviewer {

struct CaptureResult {
    bool ok = false;
    std::string error;
};

// Opens the V4L2 node, prints capabilities, inputs, timing, formats, and the
// current format. Does not stream or change the negotiated format.
CaptureResult probe_capture(const std::string& device, bool verbose);

// Streams `frames` frames with MMAP, requeueing without a userspace copy, and
// reports the observed rate. `format` selects BGR24/YUYV before streaming;
// Auto leaves the driver's negotiated format alone.
CaptureResult stream_capture(const std::string& device, std::uint32_t frames,
                             std::uint32_t buffers, CaptureFormat format);

// Prints the sc0710 module parameters and a concise /proc/sc0710-state excerpt
// when the driver is loaded.
void print_driver_status();

}  // namespace nrviewer
