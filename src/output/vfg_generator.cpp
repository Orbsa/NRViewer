#include "output/vfg_generator.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <format>
#include <string>
#include <thread>
#include <vector>

namespace nrviewer {

namespace {

constexpr int kNvcvBgra = 7;
constexpr int kNvcvU8 = 1;
constexpr int kNvcvRgb10A2 = 13;
constexpr int kNvcvP32 = 11;
constexpr int kNvcvChunky = 0;
constexpr int kNvcvCpuPinned = 2;

constexpr unsigned kBgr3 = 0x33524742u;
constexpr unsigned kP010 = 0x30313050u;
constexpr unsigned kYuyv = 0x56595559u;

std::uint32_t pack10(float r, float g, float b) {
    const auto q = [](float v) {
        return static_cast<std::uint32_t>(
            std::clamp(std::lround(v * 1023.0f), 0L, 1023L));
    };
    return q(r) | (q(g) << 10) | (q(b) << 20) | (3u << 30);
}

void store_bgra(std::uint8_t* dst, float r, float g, float b) {
    const auto q = [](float v) {
        return static_cast<std::uint8_t>(
            std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    dst[0] = q(b);
    dst[1] = q(g);
    dst[2] = q(r);
    dst[3] = 255;
}

std::uint16_t read16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

template <class Fn>
void parallel_rows(std::uint32_t height, Fn&& fn) {
    unsigned threads = std::thread::hardware_concurrency();
    threads = std::clamp(threads, 2u, 32u);
    const std::uint32_t rows = (height + threads - 1) / threads;
    std::vector<std::thread> workers;
    workers.reserve(threads);
    for (unsigned i = 0; i < threads; ++i) {
        const std::uint32_t begin = i * rows;
        const std::uint32_t end = std::min(height, begin + rows);
        if (begin >= end) break;
        workers.emplace_back([&fn, begin, end] { fn(begin, end); });
    }
    for (auto& worker : workers) worker.join();
}

}  // namespace

VfgGenerator::VfgGenerator() = default;
VfgGenerator::~VfgGenerator() { destroy_effect(); }

bool VfgGenerator::load_libraries(std::string& error) {
    if (effect_ != nullptr) return true;
    if (vfx_lib_ != nullptr) return true;

    const char* env = std::getenv("NRVIEWER_VFX_LIB_DIR");
    std::vector<std::filesystem::path> candidates;
    if (env && *env) candidates.emplace_back(env);
#ifdef NRVIEWER_VFX_LIB_DIR
    candidates.emplace_back(NRVIEWER_VFX_LIB_DIR);
#endif
    candidates.emplace_back("/usr/local/VideoFX/lib");
    candidates.emplace_back("/usr/local/VideoFX/lib64");

    std::filesystem::path directory;
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(candidate / "libnvVFXVideoFrameGeneration.so",
                                    ec)) {
            directory = candidate;
            break;
        }
    }
    if (directory.empty()) {
        error = "NVIDIA VFX SDK libraries not found (set NRVIEWER_VFX_LIB_DIR)";
        return false;
    }

    const auto open = [&](const char* name) -> void* {
        const std::string path = (directory / name).string();
        void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
        if (handle == nullptr) {
            error = std::format("dlopen({}): {}", path, dlerror());
        }
        return handle;
    };

    // Dependency order matters for the bundled VFX 1.3 wheel.
    const char* const libraries[] = {
        "libnppc.so.12",       "libnppial.so.12", "libnppicc.so.12",
        "libnppidei.so.12",    "libnppif.so.12",  "libnppig.so.12",
        "libnppim.so.12",      "libnppist.so.12", "libnppitc.so.12",
        "libcudnn.so.9",       "libNVCVImage.so", "libnvngxruntime.so",
        "libVideoFXLocal.so",  "libVideoFX.so",  "libnvVFXVideoFrameGeneration.so",
    };
    for (const char* name : libraries) {
        void* handle = open(name);
        if (handle == nullptr) {
            // NPP/cudnn names are SONAME-versioned in the wheel; a missing
            // optional dependency is fatal for VFG.
            return false;
        }
        if (std::strcmp(name, "libVideoFX.so") == 0) vfx_lib_ = handle;
        if (std::strcmp(name, "libNVCVImage.so") == 0) nvcv_lib_ = handle;
    }
    if (vfx_lib_ == nullptr || nvcv_lib_ == nullptr) {
        error = "VFX core libraries did not load";
        return false;
    }

    create_effect_ = reinterpret_cast<CreateEffect>(
        dlsym(vfx_lib_, "NvVFX_CreateEffect"));
    destroy_effect_fn_ = reinterpret_cast<DestroyEffect>(
        dlsym(vfx_lib_, "NvVFX_DestroyEffect"));
    set_u32_ = reinterpret_cast<SetU32>(dlsym(vfx_lib_, "NvVFX_SetU32"));
    set_image_ = reinterpret_cast<SetImage>(dlsym(vfx_lib_, "NvVFX_SetImage"));
    set_stream_ = reinterpret_cast<SetCudaStream>(
        dlsym(vfx_lib_, "NvVFX_SetCudaStream"));
    load_ = reinterpret_cast<Load>(dlsym(vfx_lib_, "NvVFX_Load"));
    run_ = reinterpret_cast<Run>(dlsym(vfx_lib_, "NvVFX_Run"));
    alloc_image_ = reinterpret_cast<AllocImage>(
        dlsym(nvcv_lib_, "NvCVImage_Alloc"));
    dealloc_image_ = reinterpret_cast<DeallocImage>(
        dlsym(nvcv_lib_, "NvCVImage_Dealloc"));
    stream_create_ = reinterpret_cast<StreamCreate>(
        dlsym(vfx_lib_, "NvVFX_CudaStreamCreate"));
    stream_destroy_ = reinterpret_cast<StreamDestroy>(
        dlsym(vfx_lib_, "NvVFX_CudaStreamDestroy"));
    stream_sync_ = reinterpret_cast<StreamSynchronize>(
        dlsym(vfx_lib_, "NvVFX_CudaStreamSynchronize"));

    if (create_effect_ == nullptr || destroy_effect_fn_ == nullptr ||
        set_u32_ == nullptr || set_image_ == nullptr || load_ == nullptr ||
        run_ == nullptr || alloc_image_ == nullptr || dealloc_image_ == nullptr ||
        stream_sync_ == nullptr) {
        error = "VFX symbol resolution failed";
        return false;
    }
    return true;
}

bool VfgGenerator::initialize(std::uint32_t width, std::uint32_t height,
                              bool hdr, std::string& error) {
    if (width == 0 || height == 0) {
        error = "VFG source size is zero";
        return false;
    }
    if (width_ == width && height_ == height && hdr_ == hdr &&
        effect_ != nullptr) {
        return true;
    }
    destroy_effect();
    if (!load_libraries(error)) return false;

    width_ = width;
    height_ = height;
    hdr_ = hdr;
    current_ = 1;
    have_previous_ = false;

    const int format = hdr_ ? kNvcvRgb10A2 : kNvcvBgra;
    const int type = hdr_ ? kNvcvP32 : kNvcvU8;
    for (NvCVImage& image : inputs_) {
        const int result = alloc_image_(&image, width_, height_, format, type,
                                        kNvcvChunky, kNvcvCpuPinned, 32);
        if (result != 0) {
            error = std::format("NvCVImage_Alloc(input) failed: {}", result);
            destroy_effect();
            return false;
        }
    }
    const int out_result = alloc_image_(&output_, width_, height_, format, type,
                                        kNvcvChunky, kNvcvCpuPinned, 32);
    if (out_result != 0) {
        error = std::format("NvCVImage_Alloc(output) failed: {}", out_result);
        destroy_effect();
        return false;
    }

    int result = create_effect_("VideoFrameGeneration", &effect_);
    if (result != 0 || effect_ == nullptr) {
        error = std::format("NvVFX_CreateEffect(VideoFrameGeneration): {}",
                            result);
        effect_ = nullptr;
        destroy_effect();
        return false;
    }
    set_u32_(effect_, "InputWidth", width_);
    set_u32_(effect_, "InputHeight", height_);
    set_u32_(effect_, "Mode", 1);  // MEDIUM
    set_u32_(effect_, "AutomaticShotChangeDetectionEnabled", 1);
    set_u32_(effect_, "FrameMultiplier", 2);
    set_u32_(effect_, "FrameIndex", 1);

    if (stream_create_ != nullptr) {
        const int stream_result = stream_create_(&stream_);
        if (stream_result == 0 && stream_ != nullptr) {
            own_stream_ = true;
            if (set_stream_ != nullptr) set_stream_(effect_, "CudaStream", stream_);
        }
    }

    result = set_image_(effect_, "SrcImage0", &inputs_[0]);
    if (result == 0) result = set_image_(effect_, "SrcImage1", &inputs_[1]);
    if (result == 0) result = set_image_(effect_, "DstImage0", &output_);
    if (result != 0) {
        error = std::format("NvVFX_SetImage: {}", result);
        destroy_effect();
        return false;
    }

    result = load_(effect_);
    if (result != 0) {
        error = std::format("NvVFX_Load(VideoFrameGeneration): {}", result);
        destroy_effect();
        return false;
    }
    // First Run initializes the CUDA-side model state; its output is not
    // trusted. Discard a warm-up frame so the first visible interpolated frame
    // is not black.
    set_u32_(effect_, "FrameMultiplier", 2);
    set_u32_(effect_, "FrameIndex", 1);
    if (run_(effect_, 0) == 0 && !sync(error)) return false;
    return true;
}

bool VfgGenerator::sync(std::string& error) {
    if (stream_sync_ != nullptr && stream_ != nullptr) {
        const int result = stream_sync_(stream_);
        if (result != 0) {
            error = std::format("NvVFX_CudaStreamSynchronize: {}", result);
            return false;
        }
    }
    return true;
}

bool VfgGenerator::begin(const VideoFrame& frame, int multiplier,
                         VfgFrameView& source, bool& has_previous,
                         std::string& error) {
    (void)multiplier;
    if (effect_ == nullptr) {
        error = "VFG is not initialized";
        return false;
    }
    if (frame.width != width_ || frame.height != height_) {
        error = "VFG input size changed";
        return false;
    }
    if (!convert_frame(frame, static_cast<std::uint8_t*>(inputs_[current_].pixels),
                       inputs_[current_].pitch, error)) {
        return false;
    }

    source = {inputs_[current_].pixels, inputs_[current_].pitch, width_, height_,
              hdr_};
    has_previous = have_previous_;
    if (have_previous_) {
        if (set_image_(effect_, "SrcImage0", &inputs_[1 - current_]) != 0 ||
            set_image_(effect_, "SrcImage1", &inputs_[current_]) != 0 ||
            set_image_(effect_, "DstImage0", &output_) != 0) {
            error = "NvVFX_SetImage failed";
            return false;
        }
    }
    return true;
}

bool VfgGenerator::generate(int index, int multiplier, VfgFrameView& out,
                            std::string& error) {
    if (!have_previous_) {
        error = "VFG has no previous frame";
        return false;
    }
    set_u32_(effect_, "FrameMultiplier", static_cast<unsigned>(multiplier));
    set_u32_(effect_, "FrameIndex", static_cast<unsigned>(index));
    const int result = run_(effect_, 0);
    if (result != 0) {
        error = std::format("NvVFX_Run({}): {}", index, result);
        return false;
    }
    if (!sync(error)) return false;
    out = {output_.pixels, output_.pitch, width_, height_, hdr_};
    return true;
}

void VfgGenerator::commit() {
    current_ = 1 - current_;
    have_previous_ = true;
}

void VfgGenerator::reset() {
    have_previous_ = false;
    current_ = 1;
}

void VfgGenerator::destroy_effect() {
    if (stream_ != nullptr) {
        if (stream_sync_ != nullptr) stream_sync_(stream_);
        if (own_stream_ && stream_destroy_ != nullptr) stream_destroy_(stream_);
        stream_ = nullptr;
        own_stream_ = false;
    }
    if (effect_ != nullptr && destroy_effect_fn_ != nullptr) {
        destroy_effect_fn_(effect_);
    }
    effect_ = nullptr;
    for (NvCVImage& image : inputs_) {
        if (image.pixels != nullptr && dealloc_image_ != nullptr) {
            dealloc_image_(&image);
        }
        std::memset(&image, 0, sizeof(image));
    }
    if (output_.pixels != nullptr && dealloc_image_ != nullptr) {
        dealloc_image_(&output_);
    }
    std::memset(&output_, 0, sizeof(output_));
    width_ = height_ = 0;
    hdr_ = false;
    current_ = 1;
    have_previous_ = false;
}

bool VfgGenerator::convert_frame(const VideoFrame& frame,
                                 std::uint8_t* destination, int pitch,
                                 std::string& error) {
    if (frame.fourcc == kP010) {
        if (!convert_p010(frame, destination, pitch)) {
            error = "VFG P010 conversion failed";
            return false;
        }
        return true;
    }
    if (frame.fourcc == kBgr3) {
        if (!convert_bgr24(frame, destination, pitch)) {
            error = "VFG BGR24 conversion failed";
            return false;
        }
        return true;
    }
    if (frame.fourcc == kYuyv) {
        if (!convert_yuyv(frame, destination, pitch)) {
            error = "VFG YUYV conversion failed";
            return false;
        }
        return true;
    }
    error = "VFG unsupported capture format";
    return false;
}

bool VfgGenerator::convert_p010(const VideoFrame& frame, std::uint8_t* dst,
                                int pitch) {
    const std::uint32_t w = frame.width;
    const std::uint32_t h = frame.height;
    const std::uint32_t y_stride = frame.stride;
    const std::uint32_t uv_stride = frame.stride;
    const std::uint8_t* base = frame.bytes.data();
    if (frame.bytes.size() < std::size_t(y_stride) * h + std::size_t(uv_stride) * h / 2) {
        return false;
    }
    parallel_rows(h, [&](std::uint32_t begin, std::uint32_t end) {
        for (std::uint32_t y = begin; y < end; ++y) {
            const std::uint8_t* yrow = base + std::size_t(y) * y_stride;
            const std::uint8_t* uvrow = base + std::size_t(y_stride) * h +
                                        std::size_t(y / 2) * uv_stride;
            std::uint8_t* out = dst + std::size_t(y) * pitch;
            for (std::uint32_t x = 0; x < w; ++x) {
                const float yv = float(read16(yrow + x * 2) >> 6);
                const float u = float(read16(uvrow + (x / 2) * 4) >> 6);
                const float v = float(read16(uvrow + (x / 2) * 4 + 2) >> 6);
                float yy, uu, vv;
                if (frame.limited) {
                    yy = (yv - 64.0f) / 876.0f;
                    uu = (u - 512.0f) / 896.0f;
                    vv = (v - 512.0f) / 896.0f;
                } else {
                    yy = yv / 1023.0f;
                    uu = (u - 512.0f) / 1023.0f;
                    vv = (v - 512.0f) / 1023.0f;
                }
                float r, g, b;
                if (hdr_) {
                    r = yy + 1.4746f * vv;
                    b = yy + 1.8814f * uu;
                    g = (yy - 0.2627f * r - 0.0593f * b) / 0.6780f;
                } else {
                    r = yy + 1.5748f * vv;
                    g = yy - 0.1873f * uu - 0.4681f * vv;
                    b = yy + 1.8556f * uu;
                }
                if (hdr_) {
                    reinterpret_cast<std::uint32_t*>(out)[x] = pack10(r, g, b);
                } else {
                    store_bgra(out + x * 4, r, g, b);
                }
            }
        }
    });
    return true;
}

bool VfgGenerator::convert_bgr24(const VideoFrame& frame, std::uint8_t* dst,
                                 int pitch) {
    const std::uint32_t w = frame.width;
    const std::uint32_t h = frame.height;
    if (frame.bytes.size() < std::size_t(frame.stride) * h) return false;
    parallel_rows(h, [&](std::uint32_t begin, std::uint32_t end) {
        for (std::uint32_t y = begin; y < end; ++y) {
            const std::uint8_t* row =
                frame.bytes.data() + std::size_t(y) * frame.stride;
            std::uint8_t* out = dst + std::size_t(y) * pitch;
            for (std::uint32_t x = 0; x < w; ++x) {
                float b = row[x * 3 + 0];
                float g = row[x * 3 + 1];
                float r = row[x * 3 + 2];
                if (frame.limited) {
                    b = (b - 16.0f) / 219.0f;
                    g = (g - 16.0f) / 219.0f;
                    r = (r - 16.0f) / 219.0f;
                } else {
                    b /= 255.0f;
                    g /= 255.0f;
                    r /= 255.0f;
                }
                if (hdr_) {
                    reinterpret_cast<std::uint32_t*>(out)[x] = pack10(r, g, b);
                } else {
                    store_bgra(out + x * 4, r, g, b);
                }
            }
        }
    });
    return true;
}

bool VfgGenerator::convert_yuyv(const VideoFrame& frame, std::uint8_t* dst,
                                int pitch) {
    const std::uint32_t w = frame.width;
    const std::uint32_t h = frame.height;
    if (frame.bytes.size() < std::size_t(frame.stride) * h) return false;
    parallel_rows(h, [&](std::uint32_t begin, std::uint32_t end) {
        for (std::uint32_t y = begin; y < end; ++y) {
            const std::uint8_t* row =
                frame.bytes.data() + std::size_t(y) * frame.stride;
            std::uint8_t* out = dst + std::size_t(y) * pitch;
            for (std::uint32_t x = 0; x < w; ++x) {
                const std::uint32_t pair = (x / 2) * 4;
                float yy = row[pair + 0];
                const float u = row[pair + 1];
                const float v = row[pair + 3];
                if (frame.limited) {
                    yy = (yy - 16.0f) / 219.0f;
                } else {
                    yy /= 255.0f;
                }
                const float uu =
                    (u - 128.0f) / (frame.limited ? 224.0f : 255.0f);
                const float vv =
                    (v - 128.0f) / (frame.limited ? 224.0f : 255.0f);
                const float r = yy + 1.5748f * vv;
                const float g = yy - 0.1873f * uu - 0.4681f * vv;
                const float b = yy + 1.8556f * uu;
                store_bgra(out + x * 4, r, g, b);
            }
        }
    });
    return true;
}

}  // namespace nrviewer
