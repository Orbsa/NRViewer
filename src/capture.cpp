#include "capture.h"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "log.h"

namespace nrviewer {

namespace {

int xioctl(int fd, unsigned long request, void* argument) {
    int result = 0;
    do {
        result = ioctl(fd, request, argument);
    } while (result == -1 && errno == EINTR);
    return result;
}

std::string fourcc(std::uint32_t code) {
    char text[5] = {
        static_cast<char>(code & 0xff),
        static_cast<char>((code >> 8) & 0xff),
        static_cast<char>((code >> 16) & 0xff),
        static_cast<char>((code >> 24) & 0xff),
        '\0',
    };
    bool printable = true;
    for (int i = 0; i < 4; ++i) {
        if (text[i] < 0x20 || text[i] > 0x7e) printable = false;
    }
    if (printable) return std::string(text);
    return std::format("0x{:08x}", code);
}

const char* field_name(std::uint32_t field) {
    switch (field) {
        case V4L2_FIELD_NONE: return "none";
        case V4L2_FIELD_TOP: return "top";
        case V4L2_FIELD_BOTTOM: return "bottom";
        case V4L2_FIELD_INTERLACED: return "interlaced";
        case V4L2_FIELD_SEQ_TB: return "seq-tb";
        case V4L2_FIELD_SEQ_BT: return "seq-bt";
        case V4L2_FIELD_ALTERNATE: return "alternate";
        default: return "unknown";
    }
}

const char* colorspace_name(std::uint32_t colorspace) {
    switch (colorspace) {
        case V4L2_COLORSPACE_DEFAULT: return "default";
        case V4L2_COLORSPACE_SMPTE170M: return "smpte170m";
        case V4L2_COLORSPACE_SMPTE240M: return "smpte240m";
        case V4L2_COLORSPACE_REC709: return "rec709";
        case V4L2_COLORSPACE_BT878: return "bt878";
        case V4L2_COLORSPACE_470_SYSTEM_M: return "470-system-m";
        case V4L2_COLORSPACE_470_SYSTEM_BG: return "470-system-bg";
        case V4L2_COLORSPACE_JPEG: return "jpeg";
        case V4L2_COLORSPACE_SRGB: return "srgb";
        case V4L2_COLORSPACE_OPRGB: return "oprgb";
        case V4L2_COLORSPACE_BT2020: return "bt2020";
        case V4L2_COLORSPACE_RAW: return "raw";
        case V4L2_COLORSPACE_DCI_P3: return "dci-p3";
        default: return "unknown";
    }
}

const char* xfer_name(std::uint32_t xfer) {
    switch (xfer) {
        case V4L2_XFER_FUNC_DEFAULT: return "default";
        case V4L2_XFER_FUNC_709: return "rec709";
        case V4L2_XFER_FUNC_SRGB: return "srgb";
        case V4L2_XFER_FUNC_OPRGB: return "oprgb";
        case V4L2_XFER_FUNC_SMPTE240M: return "smpte240m";
        case V4L2_XFER_FUNC_NONE: return "none";
        case V4L2_XFER_FUNC_DCI_P3: return "dci-p3";
        case V4L2_XFER_FUNC_SMPTE2084: return "pq";
        default: return "unknown";
    }
}

const char* quantization_name(std::uint32_t quantization) {
    switch (quantization) {
        case V4L2_QUANTIZATION_DEFAULT: return "default";
        case V4L2_QUANTIZATION_FULL_RANGE: return "full";
        case V4L2_QUANTIZATION_LIM_RANGE: return "limited";
        default: return "unknown";
    }
}

void print_current_format(int fd) {
    v4l2_format format{};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_G_FMT, &format) != 0) {
        log::warn("VIDIOC_G_FMT failed: {}", std::strerror(errno));
        return;
    }
    const v4l2_pix_format& pix = format.fmt.pix;
    std::cout << std::format(
        "  current: {} {}x{} {} bytes/line, {} bytes, field={}, "
        "colorspace={}, xfer={}, quant={}\n",
        fourcc(pix.pixelformat), pix.width, pix.height, pix.bytesperline,
        pix.sizeimage, field_name(pix.field), colorspace_name(pix.colorspace),
        xfer_name(pix.xfer_func), quantization_name(pix.quantization));
}

void print_inputs(int fd) {
    std::uint32_t current = 0;
    if (xioctl(fd, VIDIOC_G_INPUT, &current) != 0) current = 0;
    for (std::uint32_t index = 0;; ++index) {
        v4l2_input input{};
        input.index = index;
        if (xioctl(fd, VIDIOC_ENUMINPUT, &input) != 0) break;
        std::string status;
        if (input.status == 0) {
            status = "ok";
        } else {
            if (input.status & V4L2_IN_ST_NO_SIGNAL) status += "no-signal ";
            if (input.status & V4L2_IN_ST_NO_H_LOCK) status += "no-h-lock ";
            if (input.status & V4L2_IN_ST_NO_SYNC) status += "no-sync ";
            if (input.status & V4L2_IN_ST_NO_POWER) status += "no-power ";
            if (status.empty()) status = std::format("0x{:08x}", input.status);
        }
        std::cout << std::format("  input {}: {}{} [{}]\n", index,
                                 reinterpret_cast<const char*>(input.name),
                                 index == current ? " *" : "", status);
    }
}

void print_dv_timings(int fd) {
    v4l2_dv_timings timings{};
    int result = xioctl(fd, VIDIOC_QUERY_DV_TIMINGS, &timings);
    if (result != 0) result = xioctl(fd, VIDIOC_G_DV_TIMINGS, &timings);
    if (result != 0) {
        std::cout << "  dv-timings: unavailable (" << std::strerror(errno) << ")\n";
        return;
    }
    const v4l2_bt_timings& bt = timings.bt;
    const std::uint64_t htotal = std::uint64_t(bt.width) + bt.hfrontporch + bt.hsync +
                                 bt.hbackporch;
    const std::uint64_t vtotal = std::uint64_t(bt.height) + bt.vfrontporch + bt.vsync +
                                 bt.vbackporch;
    const double fps = (htotal != 0 && vtotal != 0)
                           ? double(bt.pixelclock) / double(htotal * vtotal)
                           : 0.0;
    std::cout << std::format(
        "  dv-timings: {}x{} @ {:.3f} Hz, pixelclock={} Hz, {}\n", bt.width,
        bt.height, fps, bt.pixelclock, bt.interlaced ? "interlaced" : "progressive");
}

void print_stream_params(int fd) {
    v4l2_streamparm params{};
    params.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_G_PARM, &params) != 0) return;
    const v4l2_fract& interval = params.parm.capture.timeperframe;
    if (interval.numerator != 0) {
        const double fps = double(interval.denominator) / double(interval.numerator);
        std::cout << std::format("  stream params: {:.3f} fps ({} / {})\n", fps,
                                 interval.denominator, interval.numerator);
    }
}

void print_formats(int fd, bool verbose) {
    for (std::uint32_t index = 0;; ++index) {
        v4l2_fmtdesc format{};
        format.index = index;
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd, VIDIOC_ENUM_FMT, &format) != 0) break;
        std::cout << std::format("  format {}: {} ({}){}\n", index,
                                 fourcc(format.pixelformat),
                                 reinterpret_cast<const char*>(format.description),
                                 (format.flags & V4L2_FMT_FLAG_COMPRESSED) ? " [compressed]" : "");
        if (!verbose) continue;

        for (std::uint32_t size_index = 0;; ++size_index) {
            v4l2_frmsizeenum size{};
            size.index = size_index;
            size.pixel_format = format.pixelformat;
            if (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &size) != 0) break;

            if (size.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                std::cout << std::format("    size: {}x{}\n", size.discrete.width,
                                         size.discrete.height);
                for (std::uint32_t interval_index = 0;; ++interval_index) {
                    v4l2_frmivalenum interval{};
                    interval.index = interval_index;
                    interval.pixel_format = format.pixelformat;
                    interval.width = size.discrete.width;
                    interval.height = size.discrete.height;
                    if (xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &interval) != 0) break;
                    if (interval.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
                        const double fps = double(interval.discrete.denominator) /
                                           double(interval.discrete.numerator);
                        std::cout << std::format("      {:.3f} fps\n", fps);
                    } else if (interval.type == V4L2_FRMIVAL_TYPE_STEPWISE) {
                        std::cout << std::format(
                            "      interval {}/{}..{}/{} step {}/{}\n",
                            interval.stepwise.min.numerator,
                            interval.stepwise.min.denominator,
                            interval.stepwise.max.numerator,
                            interval.stepwise.max.denominator,
                            interval.stepwise.step.numerator,
                            interval.stepwise.step.denominator);
                        break;
                    }
                }
            } else if (size.type == V4L2_FRMSIZE_TYPE_STEPWISE) {
                std::cout << std::format("    size: {}x{}..{}x{} step {}x{}\n",
                                         size.stepwise.min_width, size.stepwise.min_height,
                                         size.stepwise.max_width, size.stepwise.max_height,
                                         size.stepwise.step_width, size.stepwise.step_height);
                break;
            } else {
                break;
            }
        }
    }
}

std::string read_text_file(const std::string& path) {
    std::ifstream input(path);
    if (!input) return {};
    std::string value;
    std::getline(input, value);
    return value;
}

}  // namespace

CaptureResult probe_capture(const std::string& device, bool verbose) {
    const int fd = open(device.c_str(), O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        return {false, std::format("open {}: {}", device, std::strerror(errno))};
    }

    v4l2_capability capability{};
    if (xioctl(fd, VIDIOC_QUERYCAP, &capability) != 0) {
        const std::string error =
            std::format("VIDIOC_QUERYCAP {}: {}", device, std::strerror(errno));
        close(fd);
        return {false, error};
    }

    const std::uint32_t caps = (capability.capabilities & V4L2_CAP_DEVICE_CAPS) != 0
                                   ? capability.device_caps
                                   : capability.capabilities;
    std::cout << std::format("capture: {} ({})\n",
                             reinterpret_cast<const char*>(capability.card),
                             device)
              << std::format("  driver={} bus={} caps=0x{:08x} video={} streaming={}\n",
                             reinterpret_cast<const char*>(capability.driver),
                             reinterpret_cast<const char*>(capability.bus_info), caps,
                             (caps & V4L2_CAP_VIDEO_CAPTURE) != 0,
                             (caps & V4L2_CAP_STREAMING) != 0);

    print_inputs(fd);
    print_dv_timings(fd);
    print_stream_params(fd);
    print_current_format(fd);
    print_formats(fd, verbose);

    close(fd);
    return {true, {}};
}

std::uint32_t format_fourcc(CaptureFormat format) {
    switch (format) {
        case CaptureFormat::Bgr24: return V4L2_PIX_FMT_BGR24;
        case CaptureFormat::Yuyv: return V4L2_PIX_FMT_YUYV;
        case CaptureFormat::P010: return v4l2_fourcc('P', '0', '1', '0');
        case CaptureFormat::Auto: return 0;
    }
    return 0;
}

CaptureResult stream_capture(const std::string& device, std::uint32_t frames,
                             std::uint32_t buffers, CaptureFormat format) {
    if (frames == 0) return {true, {}};
    if (buffers < 2) buffers = 2;
    if (buffers > 32) buffers = 32;

    const int fd = open(device.c_str(), O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        return {false, std::format("open {}: {}", device, std::strerror(errno))};
    }

    v4l2_format current{};
    current.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_G_FMT, &current) != 0) {
        const std::string error = std::format("VIDIOC_G_FMT: {}", std::strerror(errno));
        close(fd);
        return {false, error};
    }
    const std::uint32_t requested_fourcc = format_fourcc(format);
    if (requested_fourcc != 0 && requested_fourcc != current.fmt.pix.pixelformat) {
        v4l2_format requested = current;
        requested.fmt.pix.pixelformat = requested_fourcc;
        requested.fmt.pix.field = V4L2_FIELD_NONE;
        if (xioctl(fd, VIDIOC_S_FMT, &requested) != 0) {
            const std::string error = std::format("VIDIOC_S_FMT {}: {}", fourcc(requested_fourcc),
                                                  std::strerror(errno));
            close(fd);
            return {false, error};
        }
        current = requested;
    }
    const v4l2_pix_format& pix = current.fmt.pix;
    std::cout << std::format("stream: {} {}x{} {} bytes/line, {} bytes/frame\n",
                             fourcc(pix.pixelformat), pix.width, pix.height,
                             pix.bytesperline, pix.sizeimage);

    v4l2_requestbuffers request{};
    request.count = buffers;
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_REQBUFS, &request) != 0) {
        const std::string error = std::format("VIDIOC_REQBUFS: {}", std::strerror(errno));
        close(fd);
        return {false, error};
    }
    if (request.count < 2) {
        close(fd);
        return {false, std::format("driver returned only {} buffers", request.count)};
    }

    struct MappedBuffer {
        void* address = nullptr;
        std::size_t length = 0;
    };
    std::vector<MappedBuffer> mappings;
    mappings.reserve(request.count);
    bool ok = true;
    std::string error;

    for (std::uint32_t index = 0; index < request.count; ++index) {
        v4l2_buffer buffer{};
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        buffer.index = index;
        if (xioctl(fd, VIDIOC_QUERYBUF, &buffer) != 0) {
            error = std::format("VIDIOC_QUERYBUF {}: {}", index, std::strerror(errno));
            ok = false;
            break;
        }
        void* address = mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                             static_cast<off_t>(buffer.m.offset));
        if (address == MAP_FAILED) {
            error = std::format("mmap {}: {}", index, std::strerror(errno));
            ok = false;
            break;
        }
        mappings.push_back({address, buffer.length});
        if (xioctl(fd, VIDIOC_QBUF, &buffer) != 0) {
            error = std::format("VIDIOC_QBUF {}: {}", index, std::strerror(errno));
            ok = false;
            break;
        }
    }

    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ok && xioctl(fd, VIDIOC_STREAMON, &type) != 0) {
        error = std::format("VIDIOC_STREAMON: {}", std::strerror(errno));
        ok = false;
    }

    std::uint32_t received = 0;
    std::uint32_t errors = 0;
    double first_timestamp = 0.0;
    double last_timestamp = 0.0;
    const auto start = std::chrono::steady_clock::now();

    while (ok && received < frames) {
        pollfd descriptor{fd, POLLIN, 0};
        const int polled = poll(&descriptor, 1, 2000);
        if (polled < 0) {
            error = std::format("poll: {}", std::strerror(errno));
            ok = false;
            break;
        }
        if (polled == 0) {
            error = "poll timed out waiting for a frame";
            ok = false;
            break;
        }

        v4l2_buffer buffer{};
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd, VIDIOC_DQBUF, &buffer) != 0) {
            error = std::format("VIDIOC_DQBUF: {}", std::strerror(errno));
            ok = false;
            break;
        }
        if ((buffer.flags & V4L2_BUF_FLAG_ERROR) != 0) ++errors;
        const double timestamp = double(buffer.timestamp.tv_sec) +
                                 double(buffer.timestamp.tv_usec) / 1'000'000.0;
        if (received == 0) first_timestamp = timestamp;
        last_timestamp = timestamp;
        ++received;
        if (xioctl(fd, VIDIOC_QBUF, &buffer) != 0) {
            error = std::format("VIDIOC_QBUF: {}", std::strerror(errno));
            ok = false;
            break;
        }
    }

    if (received != 0) {
        const auto end = std::chrono::steady_clock::now();
        const double elapsed =
            std::chrono::duration<double>(end - start).count();
        const double wall_fps = elapsed > 0.0 ? double(received) / elapsed : 0.0;
        const double stamp_span = last_timestamp - first_timestamp;
        const double stamp_fps = stamp_span > 0.0 ? double(received - 1) / stamp_span : 0.0;
        std::cout << std::format(
            "stream: received={} errors={} elapsed={:.3f}s wallFps={:.2f} "
            "timestampFps={:.2f}\n",
            received, errors, elapsed, wall_fps, stamp_fps);
    }

    if (ok) {
        if (xioctl(fd, VIDIOC_STREAMOFF, &type) != 0) {
            log::warn("VIDIOC_STREAMOFF: {}", std::strerror(errno));
        }
    }
    for (const MappedBuffer& mapping : mappings) {
        if (mapping.address != nullptr) {
            munmap(mapping.address, mapping.length);
        }
    }
    close(fd);

    if (!ok) return {false, error};
    return {true, {}};
}

void print_driver_status() {
    static constexpr const char* parameters[] = {
        "sw_tonemap", "hdr_bgr24", "zero_copy", "color_deep", "irq_service",
    };
    bool any = false;
    for (const char* parameter : parameters) {
        const std::string path =
            std::format("/sys/module/sc0710/parameters/{}", parameter);
        const std::string value = read_text_file(path);
        if (!value.empty()) {
            any = true;
            std::cout << std::format("sc0710: {}={}\n", parameter, value);
        }
    }
    if (!any) {
        std::cout << "sc0710: module parameters unavailable\n";
    } else {
        const std::string tonemap = read_text_file("/sys/module/sc0710/parameters/sw_tonemap");
        const std::string zero_copy = read_text_file("/sys/module/sc0710/parameters/zero_copy");
        if (tonemap == "1") {
            log::warn("sc0710 is software-tonemapping HDR to SDR; load with "
                      "sw_tonemap=0 hdr_bgr24=1 zero_copy=1 for BGR24 PQ capture");
        }
        if (zero_copy == "0") {
            log::info("sc0710 zero_copy=0: capture uses the driver copy path");
        }
    }

    std::ifstream state("/proc/sc0710-state");
    if (!state) {
        std::cout << "sc0710: /proc/sc0710-state unavailable\n";
        return;
    }
    std::cout << "sc0710 state:\n";
    std::string line;
    for (int lines = 0; lines < 16 && std::getline(state, line); ++lines) {
        std::cout << "  " << line << '\n';
        if (line == "  ch[0]") break;
    }
}

}  // namespace nrviewer
