#include "config.h"

#include <cstdlib>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include <toml++/toml.hpp>

namespace nrviewer {

namespace {

std::filesystem::path home_dir() {
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(home);
    }
    return std::filesystem::current_path();
}

std::filesystem::path xdg_dir(const char* variable, std::string_view fallback) {
    if (const char* value = std::getenv(variable); value != nullptr && *value != '\0') {
        return std::filesystem::path(value);
    }
    return home_dir() / fallback;
}

CaptureFormat parse_capture_format(std::string_view value) {
    if (value == "bgr24" || value == "bgr3") return CaptureFormat::Bgr24;
    if (value == "yuyv" || value == "yuy2") return CaptureFormat::Yuyv;
    if (value == "p010") return CaptureFormat::P010;
    return CaptureFormat::Auto;
}

template <class Node>
std::string read_string(const toml::node_view<Node>& node, std::string fallback) {
    if (auto value = node.template value<std::string>()) return *value;
    return fallback;
}

template <class Node>
std::uint32_t read_u32(const toml::node_view<Node>& node, std::uint32_t fallback) {
    if (auto value = node.template value<std::int64_t>(); value && *value >= 0) {
        return static_cast<std::uint32_t>(*value);
    }
    return fallback;
}

template <class Node>
std::int32_t read_i32(const toml::node_view<Node>& node, std::int32_t fallback) {
    if (auto value = node.template value<std::int64_t>()) {
        return static_cast<std::int32_t>(*value);
    }
    return fallback;
}

template <class Node>
bool read_bool(const toml::node_view<Node>& node, bool fallback) {
    if (auto value = node.template value<bool>()) return *value;
    return fallback;
}

template <class Node>
double read_double(const toml::node_view<Node>& node, double fallback) {
    if (auto value = node.template value<double>()) return *value;
    if (auto value = node.template value<std::int64_t>()) return static_cast<double>(*value);
    return fallback;
}

}  // namespace

std::string_view to_string(CaptureFormat format) {
    switch (format) {
        case CaptureFormat::Auto: return "auto";
        case CaptureFormat::Bgr24: return "bgr24";
        case CaptureFormat::Yuyv: return "yuyv";
        case CaptureFormat::P010: return "p010";
    }
    return "auto";
}

Config Config::defaults() { return {}; }

std::filesystem::path Config::default_path() {
    return xdg_dir("XDG_CONFIG_HOME", ".config") / "NRViewer" / "config.toml";
}

std::filesystem::path Config::state_dir() {
    return xdg_dir("XDG_STATE_HOME", ".local/state") / "NRViewer";
}

std::optional<Config> Config::load(const std::filesystem::path& path,
                                   std::string& error, bool& missing) {
    Config cfg = defaults();
    missing = false;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        missing = true;
        return cfg;
    }

    toml::table root;
    try {
        root = toml::parse_file(path.string());
    } catch (const toml::parse_error& parse_error) {
        std::ostringstream message;
        message << parse_error;
        error = std::format("{}: {}", path.string(), message.str());
        return std::nullopt;
    } catch (const std::exception& exception) {
        error = std::format("{}: {}", path.string(), exception.what());
        return std::nullopt;
    }

    if (auto section = root["capture"]; section.is_table()) {
        cfg.capture.device = read_string(section["device"], cfg.capture.device);
        cfg.capture.format = parse_capture_format(
            read_string(section["format"], std::string(to_string(cfg.capture.format))));
        cfg.capture.width = read_u32(section["width"], cfg.capture.width);
        cfg.capture.height = read_u32(section["height"], cfg.capture.height);
        cfg.capture.fps = read_u32(section["fps"], cfg.capture.fps);
        cfg.capture.buffers = read_u32(section["buffers"], cfg.capture.buffers);
        cfg.capture.decimate = read_u32(section["decimate"], cfg.capture.decimate);
        cfg.capture.zero_copy = read_bool(section["zero_copy"], cfg.capture.zero_copy);
        cfg.capture.hdr = read_string(section["hdr"], cfg.capture.hdr);
        cfg.capture.quantization =
            read_string(section["quantization"], cfg.capture.quantization);
    }
    if (auto section = root["audio"]; section.is_table()) {
        cfg.audio.backend = read_string(section["backend"], cfg.audio.backend);
        cfg.audio.source = read_string(section["source"], cfg.audio.source);
        cfg.audio.alsa_device = read_string(section["alsa_device"], cfg.audio.alsa_device);
        cfg.audio.delay_ms = read_u32(section["delay_ms"], cfg.audio.delay_ms);
        cfg.audio.av_offset_ms = read_i32(section["av_offset_ms"], cfg.audio.av_offset_ms);
        cfg.audio.volume = read_double(section["volume"], cfg.audio.volume);
    }
    if (auto section = root["display"]; section.is_table()) {
        cfg.display.output = read_string(section["output"], cfg.display.output);
        cfg.display.fullscreen = read_bool(section["fullscreen"], cfg.display.fullscreen);
        cfg.display.hdr = read_string(section["hdr"], cfg.display.hdr);
        cfg.display.refresh = read_u32(section["refresh"], cfg.display.refresh);
        cfg.display.present = read_string(section["present"], cfg.display.present);
        cfg.display.vrr = read_bool(section["vrr"], cfg.display.vrr);
        cfg.display.mastering_nits =
            read_u32(section["mastering_nits"], cfg.display.mastering_nits);
        cfg.display.paper_white_nits =
            read_u32(section["paper_white_nits"], cfg.display.paper_white_nits);
        cfg.display.tonemap = read_string(section["tonemap"], cfg.display.tonemap);
    }
    if (auto section = root["neural"]; section.is_table()) {
        cfg.neural.enabled = read_bool(section["enabled"], cfg.neural.enabled);
        cfg.neural.backend = read_string(section["backend"], cfg.neural.backend);
        cfg.neural.size = read_string(section["size"], cfg.neural.size);
        cfg.neural.dll = read_string(section["dll"], cfg.neural.dll);
        cfg.neural.helper = read_string(section["helper"], cfg.neural.helper);
        cfg.neural.runner = read_string(section["runner"], cfg.neural.runner);
        cfg.neural.preset = read_string(section["preset"], cfg.neural.preset);
        cfg.neural.intensity = read_double(section["intensity"], cfg.neural.intensity);
    }
    if (auto section = root["mfg"]; section.is_table()) {
        cfg.mfg.backend = read_string(section["backend"], cfg.mfg.backend);
        cfg.mfg.mode = read_string(section["mode"], cfg.mfg.mode);
        cfg.mfg.multiplier = read_u32(section["multiplier"], cfg.mfg.multiplier);
        cfg.mfg.flow = read_string(section["flow"], cfg.mfg.flow);
        cfg.mfg.late_policy = read_string(section["late_policy"], cfg.mfg.late_policy);
    }
    if (auto section = root["stats"]; section.is_table()) {
        cfg.stats.log_interval_s = read_u32(section["log_interval_s"], cfg.stats.log_interval_s);
        cfg.stats.overlay = read_bool(section["overlay"], cfg.stats.overlay);
    }

    if (cfg.capture.buffers < 2) cfg.capture.buffers = 2;
    if (cfg.capture.buffers > 32) cfg.capture.buffers = 32;
    if (cfg.capture.decimate < 1) cfg.capture.decimate = 1;
    if (cfg.capture.decimate > 8) cfg.capture.decimate = 8;
    return cfg;
}

std::string Config::to_toml() const {
    toml::table root;

    toml::table cap;
    cap.insert("device", capture.device);
    cap.insert("format", std::string(to_string(capture.format)));
    cap.insert("width", static_cast<std::int64_t>(capture.width));
    cap.insert("height", static_cast<std::int64_t>(capture.height));
    cap.insert("fps", static_cast<std::int64_t>(capture.fps));
    cap.insert("buffers", static_cast<std::int64_t>(capture.buffers));
    cap.insert("decimate", static_cast<std::int64_t>(capture.decimate));
    cap.insert("zero_copy", capture.zero_copy);
    cap.insert("hdr", capture.hdr);
    cap.insert("quantization", capture.quantization);
    root.insert("capture", std::move(cap));

    toml::table aud;
    aud.insert("backend", audio.backend);
    aud.insert("source", audio.source);
    aud.insert("alsa_device", audio.alsa_device);
    aud.insert("delay_ms", static_cast<std::int64_t>(audio.delay_ms));
    aud.insert("av_offset_ms", static_cast<std::int64_t>(audio.av_offset_ms));
    aud.insert("volume", audio.volume);
    root.insert("audio", std::move(aud));

    toml::table disp;
    disp.insert("output", display.output);
    disp.insert("fullscreen", display.fullscreen);
    disp.insert("hdr", display.hdr);
    disp.insert("refresh", static_cast<std::int64_t>(display.refresh));
    disp.insert("present", display.present);
    disp.insert("vrr", display.vrr);
    disp.insert("mastering_nits", static_cast<std::int64_t>(display.mastering_nits));
    disp.insert("paper_white_nits", static_cast<std::int64_t>(display.paper_white_nits));
    disp.insert("tonemap", display.tonemap);
    root.insert("display", std::move(disp));

    toml::table neu;
    neu.insert("enabled", neural.enabled);
    neu.insert("backend", neural.backend);
    neu.insert("size", neural.size);
    neu.insert("dll", neural.dll);
    neu.insert("helper", neural.helper);
    neu.insert("runner", neural.runner);
    neu.insert("preset", neural.preset);
    neu.insert("intensity", neural.intensity);
    root.insert("neural", std::move(neu));

    toml::table gen;
    gen.insert("backend", mfg.backend);
    gen.insert("mode", mfg.mode);
    gen.insert("multiplier", static_cast<std::int64_t>(mfg.multiplier));
    gen.insert("flow", mfg.flow);
    gen.insert("late_policy", mfg.late_policy);
    root.insert("mfg", std::move(gen));

    toml::table st;
    st.insert("log_interval_s", static_cast<std::int64_t>(stats.log_interval_s));
    st.insert("overlay", stats.overlay);
    root.insert("stats", std::move(st));

    std::ostringstream out;
    out << root;
    return out.str();
}

std::string Config::describe() const {
    return std::format(
        "capture: device={} format={} hdr={} buffers={} decimate={}\n"
        "audio:   backend={} source={} delay={}ms volume={:.2f}\n"
        "display: output={} hdr={} refresh={} present={} vrr={}\n"
        "neural:  enabled={} backend={} size={} preset={} intensity={:.2f}\n"
        "mfg:     backend={} mode={} multiplier={} flow={}\n"
        "stats:   interval={}s overlay={}\n",
        capture.device, to_string(capture.format), capture.hdr, capture.buffers,
        capture.decimate, audio.backend,
        audio.source.empty() ? "<auto>" : audio.source, audio.delay_ms,
        audio.volume, display.output, display.hdr, display.refresh, display.present,
        display.vrr ? "on" : "off", neural.enabled ? "on" : "off", neural.backend,
        neural.size, neural.preset, neural.intensity, mfg.backend, mfg.mode,
        mfg.multiplier, mfg.flow, stats.log_interval_s, stats.overlay ? "on" : "off");
}

bool Config::write_default(const std::filesystem::path& path, bool force,
                           std::string& error) const {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        error = std::format("cannot create {}: {}", path.parent_path().string(), ec.message());
        return false;
    }
    if (std::filesystem::exists(path, ec) && !force) {
        error = std::format("{} already exists; use --force to overwrite", path.string());
        return false;
    }

    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        error = std::format("cannot open {} for writing", path.string());
        return false;
    }
    out << "# NRViewer generated configuration.\n"
           "# Edit this file; unknown keys are currently ignored.\n\n"
        << to_toml();
    if (!out) {
        error = std::format("failed while writing {}", path.string());
        return false;
    }
    return true;
}

}  // namespace nrviewer
