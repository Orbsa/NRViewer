#include "output/capture_source.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <format>
#include <string>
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

std::uint32_t fourcc_for(CaptureFormat format) {
    switch (format) {
        case CaptureFormat::Bgr24: return V4L2_PIX_FMT_BGR24;
        case CaptureFormat::Yuyv: return V4L2_PIX_FMT_YUYV;
        case CaptureFormat::P010: return v4l2_fourcc('P', '0', '1', '0');
        case CaptureFormat::Auto: return 0;
    }
    return 0;
}

std::string fourcc_text(std::uint32_t code) {
    char text[5] = {
        static_cast<char>(code & 0xff),
        static_cast<char>((code >> 8) & 0xff),
        static_cast<char>((code >> 16) & 0xff),
        static_cast<char>((code >> 24) & 0xff),
        '\0',
    };
    return std::string(text);
}

}  // namespace

struct CaptureSource::Impl {
    struct Mapping {
        void* address = nullptr;
        std::size_t length = 0;
    };

    std::string device;
    CaptureFormat requested_format = CaptureFormat::Auto;
    std::uint32_t buffers = 8;
    std::uint32_t decimate = 1;
    std::uint64_t dequeued = 0;
    int fd = -1;
    v4l2_format format{};
    std::vector<Mapping> mappings;
    bool streaming = false;
    bool hdr = false;
    bool limited = true;
    std::uint64_t sequence = 0;
};

CaptureSource::CaptureSource(std::string device, CaptureFormat format,
                             std::uint32_t buffers, std::uint32_t decimate)
    : impl_(std::make_unique<Impl>()) {
    impl_->device = std::move(device);
    impl_->requested_format = format;
    impl_->buffers = buffers < 2 ? 2 : (buffers > 32 ? 32 : buffers);
    impl_->decimate = decimate < 1 ? 1 : (decimate > 8 ? 8 : decimate);
}

CaptureSource::~CaptureSource() { close(); }

bool CaptureSource::is_open() const { return impl_ && impl_->fd >= 0; }

bool CaptureSource::open(std::string& error) {
    close();
    Impl& impl = *impl_;
    impl.fd = ::open(impl.device.c_str(), O_RDWR | O_NONBLOCK);
    if (impl.fd < 0) {
        error = std::format("open {}: {}", impl.device, std::strerror(errno));
        return false;
    }

    impl.format = {};
    impl.format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(impl.fd, VIDIOC_G_FMT, &impl.format) != 0) {
        error = std::format("VIDIOC_G_FMT: {}", std::strerror(errno));
        close();
        return false;
    }

    const std::uint32_t requested = fourcc_for(impl.requested_format);
    if (requested != 0 && requested != impl.format.fmt.pix.pixelformat) {
        v4l2_format wanted = impl.format;
        wanted.fmt.pix.pixelformat = requested;
        wanted.fmt.pix.field = V4L2_FIELD_NONE;
        if (xioctl(impl.fd, VIDIOC_S_FMT, &wanted) != 0) {
            error = std::format("VIDIOC_S_FMT {}: {}", fourcc_text(requested),
                                std::strerror(errno));
            close();
            return false;
        }
        impl.format = wanted;
    }

    const v4l2_pix_format& pix = impl.format.fmt.pix;
    impl.hdr = pix.colorspace == V4L2_COLORSPACE_BT2020 &&
               pix.xfer_func == V4L2_XFER_FUNC_SMPTE2084;
    impl.limited = pix.quantization != V4L2_QUANTIZATION_FULL_RANGE;

    log::info("capture: {} {}x{} stride={} hdr={} limited={} decimate={}",
              fourcc_text(pix.pixelformat), pix.width, pix.height, pix.bytesperline,
              impl.hdr ? "yes" : "no", impl.limited ? "yes" : "no",
              impl.decimate);

    v4l2_requestbuffers request{};
    request.count = impl.buffers;
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    if (xioctl(impl.fd, VIDIOC_REQBUFS, &request) != 0) {
        error = std::format("VIDIOC_REQBUFS: {}", std::strerror(errno));
        close();
        return false;
    }
    if (request.count < 2) {
        error = std::format("driver returned only {} buffers", request.count);
        close();
        return false;
    }

    impl.mappings.reserve(request.count);
    for (std::uint32_t index = 0; index < request.count; ++index) {
        v4l2_buffer buffer{};
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        buffer.index = index;
        if (xioctl(impl.fd, VIDIOC_QUERYBUF, &buffer) != 0) {
            error = std::format("VIDIOC_QUERYBUF {}: {}", index, std::strerror(errno));
            close();
            return false;
        }
        void* address = mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE,
                             MAP_SHARED, impl.fd, static_cast<off_t>(buffer.m.offset));
        if (address == MAP_FAILED) {
            error = std::format("mmap {}: {}", index, std::strerror(errno));
            close();
            return false;
        }
        impl.mappings.push_back({address, buffer.length});
        if (xioctl(impl.fd, VIDIOC_QBUF, &buffer) != 0) {
            error = std::format("VIDIOC_QBUF {}: {}", index, std::strerror(errno));
            close();
            return false;
        }
    }

    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(impl.fd, VIDIOC_STREAMON, &type) != 0) {
        error = std::format("VIDIOC_STREAMON: {}", std::strerror(errno));
        close();
        return false;
    }
    impl.streaming = true;
    return true;
}

CaptureStatus CaptureSource::read(VideoFrame& frame, int timeout_ms,
                                  std::string& error) {
    Impl& impl = *impl_;
    if (impl.fd < 0) {
        error = "capture source is not open";
        return CaptureStatus::Error;
    }

    pollfd descriptor{impl.fd, POLLIN, 0};
    const int polled = poll(&descriptor, 1, timeout_ms);
    if (polled == 0) return CaptureStatus::Timeout;
    if (polled < 0) {
        if (errno == EINTR) return CaptureStatus::Timeout;
        error = std::format("poll: {}", std::strerror(errno));
        return CaptureStatus::Error;
    }

    v4l2_buffer buffer{};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_MMAP;
    if (xioctl(impl.fd, VIDIOC_DQBUF, &buffer) != 0) {
        if (errno == EAGAIN) return CaptureStatus::Timeout;
        error = std::format("VIDIOC_DQBUF: {}", std::strerror(errno));
        return CaptureStatus::Error;
    }

    const bool skip = impl.decimate > 1 &&
                      (impl.dequeued++ % impl.decimate) != 0;
    if (skip) {
        if ((buffer.flags & V4L2_BUF_FLAG_ERROR) != 0) {
            log::warn("capture buffer {} flagged V4L2_BUF_FLAG_ERROR", buffer.index);
        }
        if (xioctl(impl.fd, VIDIOC_QBUF, &buffer) != 0) {
            error = std::format("VIDIOC_QBUF: {}", std::strerror(errno));
            return CaptureStatus::Error;
        }
        return CaptureStatus::Skipped;
    }

    const v4l2_pix_format& pix = impl.format.fmt.pix;
    const std::size_t size = pix.sizeimage;
    frame.bytes.resize(size);
    if (buffer.index >= impl.mappings.size()) {
        error = std::format("driver returned invalid buffer index {}", buffer.index);
        return CaptureStatus::Error;
    }
    const std::size_t copied =
        buffer.bytesused != 0 ? std::min<std::size_t>(size, buffer.bytesused) : size;
    std::memcpy(frame.bytes.data(), impl.mappings[buffer.index].address,
                std::min(size, impl.mappings[buffer.index].length));
    if (copied < size) {
        std::memset(frame.bytes.data() + copied, 0, size - copied);
    }
    frame.width = pix.width;
    frame.height = pix.height;
    frame.stride = pix.bytesperline;
    frame.fourcc = pix.pixelformat;
    frame.hdr = impl.hdr;
    frame.limited = impl.limited;
    frame.timestamp = double(buffer.timestamp.tv_sec) +
                      double(buffer.timestamp.tv_usec) / 1'000'000.0;
    frame.sequence = ++impl.sequence;

    if ((buffer.flags & V4L2_BUF_FLAG_ERROR) != 0) {
        log::warn("capture buffer {} flagged V4L2_BUF_FLAG_ERROR", buffer.index);
    }
    if (xioctl(impl.fd, VIDIOC_QBUF, &buffer) != 0) {
        error = std::format("VIDIOC_QBUF: {}", std::strerror(errno));
        return CaptureStatus::Error;
    }
    return CaptureStatus::Frame;
}

void CaptureSource::close() {
    if (!impl_) return;
    Impl& impl = *impl_;
    if (impl.fd < 0) return;
    if (impl.streaming) {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(impl.fd, VIDIOC_STREAMOFF, &type);
        impl.streaming = false;
    }
    for (const Impl::Mapping& mapping : impl.mappings) {
        if (mapping.address != nullptr) munmap(mapping.address, mapping.length);
    }
    impl.mappings.clear();
    ::close(impl.fd);
    impl.fd = -1;
}

}  // namespace nrviewer
