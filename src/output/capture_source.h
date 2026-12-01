#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "config.h"
#include "output/video_frame.h"

namespace nrviewer {

enum class CaptureStatus { Frame, Timeout, Skipped, Error };

class CaptureSource {
  public:
    CaptureSource(std::string device, CaptureFormat format, std::uint32_t buffers,
                  std::uint32_t decimate = 1);
    ~CaptureSource();

    CaptureSource(const CaptureSource&) = delete;
    CaptureSource& operator=(const CaptureSource&) = delete;

    bool open(std::string& error);
    CaptureStatus read(VideoFrame& frame, int timeout_ms, std::string& error);
    void close();
    bool is_open() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nrviewer
