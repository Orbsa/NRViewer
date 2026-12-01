#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace nrviewer {

enum class CaptureFormat { Auto, Bgr24, Yuyv, P010 };

struct CaptureConfig {
    std::string device = "/dev/video0";
    CaptureFormat format = CaptureFormat::Auto;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fps = 0;
    std::uint32_t buffers = 8;
    std::uint32_t decimate = 1;
    bool zero_copy = true;
    std::string hdr = "auto";
    std::string quantization = "auto";
};

struct AudioConfig {
    std::string backend = "pipewire";
    std::string source;
    std::string alsa_device = "hw:0";
    std::uint32_t delay_ms = 20;
    std::int32_t av_offset_ms = 0;
    double volume = 0.30;
};

struct DisplayConfig {
    std::string output = "DP-3";
    bool fullscreen = true;
    std::string hdr = "auto";
    std::uint32_t refresh = 240;
    std::string present = "mailbox";
    bool vrr = true;
    std::uint32_t mastering_nits = 1000;
    std::uint32_t paper_white_nits = 203;
    std::string tonemap = "bt2390";
};

struct NeuralConfig {
    // Reserved for the unimplemented DLSS 5 NR path. Do not advertise this as
    // available until an NR bridge exists.
    bool enabled = false;
    std::string backend = "off";
    std::string size = "1080p";
    std::string dll;
    std::string helper;
    std::string runner;
    std::string preset = "natural";
    double intensity = 1.0;
};

struct MfgConfig {
    std::string backend = "ngx-dlssg";
    std::string mode = "off";
    std::uint32_t multiplier = 3;
    std::string flow = "4k";
    std::string late_policy = "drop-generated";
};

struct StatsConfig {
    std::uint32_t log_interval_s = 5;
    bool overlay = false;
};

struct Config {
    CaptureConfig capture;
    AudioConfig audio;
    DisplayConfig display;
    NeuralConfig neural;
    MfgConfig mfg;
    StatsConfig stats;

    static Config defaults();
    static std::filesystem::path default_path();
    static std::filesystem::path state_dir();

    // Returns nullopt on parse failure. A missing file returns defaults with
    // `missing` set; the caller decides whether to create it.
    static std::optional<Config> load(const std::filesystem::path& path,
                                      std::string& error, bool& missing);

    std::string to_toml() const;
    std::string describe() const;
    bool write_default(const std::filesystem::path& path, bool force,
                       std::string& error) const;
};

std::string_view to_string(CaptureFormat format);

}  // namespace nrviewer
