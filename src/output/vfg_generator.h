#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "output/video_frame.h"

namespace nrviewer {

// NVIDIA NvCVImage descriptor. Kept local so the app does not need the
// proprietary VFX SDK headers at build time.
struct NvCVImage {
    unsigned int width = 0;
    unsigned int height = 0;
    int pitch = 0;
    int pixelFormat = 0;
    int componentType = 0;
    unsigned char pixelBytes = 0;
    unsigned char componentBytes = 0;
    unsigned char numComponents = 0;
    unsigned char planar = 0;
    unsigned char gpuMem = 0;
    unsigned char colorspace = 0;
    void* pixels = nullptr;
    void* deletePtr = nullptr;
    void (*deleteProc)(void*) = nullptr;
    unsigned long long bufferBytes = 0;
};

struct CUstream_st;
using CUstream = CUstream_st*;

struct VfgFrameView {
    const void* pixels = nullptr;
    int pitch = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool hdr = false;
};

// Video Frame Generation wrapper for one fixed source size and bit depth.
// Frames are staged through pinned host memory; VFG accepts that directly and
// avoids a Vulkan/CUDA external-memory bridge.
class VfgGenerator {
  public:
    VfgGenerator();
    ~VfgGenerator();

    VfgGenerator(const VfgGenerator&) = delete;
    VfgGenerator& operator=(const VfgGenerator&) = delete;

    bool initialize(std::uint32_t width, std::uint32_t height, bool hdr,
                    std::string& error);
    bool available() const { return effect_ != nullptr; }
    int max_multiplier() const { return 3; }

    // Convert the source frame into the next input image. On the first frame
    // there is no previous image, so no generated frames are produced.
    bool begin(const VideoFrame& frame, int multiplier, VfgFrameView& source,
               bool& has_previous, std::string& error);

    // Generate one intermediate frame. index is 1..multiplier-1.
    bool generate(int index, int multiplier, VfgFrameView& out,
                  std::string& error);

    // Make the current frame the previous frame for the next pair.
    void commit();

    void reset();

  private:
    using CreateEffect = int (*)(const char*, void**);
    using DestroyEffect = void (*)(void*);
    using SetU32 = int (*)(void*, const char*, unsigned int);
    using SetImage = int (*)(void*, const char*, NvCVImage*);
    using SetCudaStream = int (*)(void*, const char*, CUstream);
    using Load = int (*)(void*);
    using Run = int (*)(void*, int);
    using AllocImage = int (*)(NvCVImage*, unsigned int, unsigned int, int,
                               int, int, int, unsigned int);
    using DeallocImage = int (*)(NvCVImage*);
    using StreamCreate = int (*)(CUstream*);
    using StreamDestroy = int (*)(CUstream);
    using StreamSynchronize = int (*)(CUstream);

    bool load_libraries(std::string& error);
    void destroy_effect();
    bool convert_frame(const VideoFrame& frame, std::uint8_t* destination,
                       int pitch, std::string& error);
    bool convert_p010(const VideoFrame& frame, std::uint8_t* destination,
                      int pitch);
    bool convert_bgr24(const VideoFrame& frame, std::uint8_t* destination,
                       int pitch);
    bool convert_yuyv(const VideoFrame& frame, std::uint8_t* destination,
                      int pitch);
    bool sync(std::string& error);

    void* vfx_lib_ = nullptr;
    void* nvcv_lib_ = nullptr;
    CreateEffect create_effect_ = nullptr;
    DestroyEffect destroy_effect_fn_ = nullptr;
    SetU32 set_u32_ = nullptr;
    SetImage set_image_ = nullptr;
    SetCudaStream set_stream_ = nullptr;
    Load load_ = nullptr;
    Run run_ = nullptr;
    AllocImage alloc_image_ = nullptr;
    DeallocImage dealloc_image_ = nullptr;
    StreamCreate stream_create_ = nullptr;
    StreamDestroy stream_destroy_ = nullptr;
    StreamSynchronize stream_sync_ = nullptr;

    void* effect_ = nullptr;
    CUstream stream_ = nullptr;
    bool own_stream_ = false;
    NvCVImage inputs_[2]{};
    NvCVImage output_{};
    int current_ = 1;
    bool have_previous_ = false;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    bool hdr_ = false;
};

}  // namespace nrviewer
