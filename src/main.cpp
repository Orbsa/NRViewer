#include <charconv>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

#include "app.h"
#include "capture.h"
#include "config.h"
#include "gpu.h"
#include "log.h"

#ifndef NRVIEWER_VERSION
#define NRVIEWER_VERSION "dev"
#endif

namespace {

struct Options {
    std::filesystem::path config_path;
    std::string device;
    std::uint32_t stream_frames = 0;
    bool print_config = false;
    bool write_config = false;
    bool force = false;
    bool gpu = true;
    bool verbose = false;
    bool probe = false;
    bool help = false;
    bool version = false;
};

void print_usage(std::string_view program) {
    std::cout << std::format(
        "NRViewer {} — HDR capture viewer\n\n"
        "usage: {} [options]\n\n"
        "  (default)           open the fullscreen capture window\n"
        "  --config PATH       config file (default: ~/.config/NRViewer/config.toml)\n"
        "  --device PATH       override capture device\n"
        "  --probe             capture + Vulkan preflight, no window\n"
        "  --stream N          stream N frames with MMAP and report the rate\n"
        "  --print-config      print the effective config as TOML and exit\n"
        "  --write-config      write the default config and exit\n"
        "  --force             overwrite an existing config with --write-config\n"
        "  --no-gpu            skip the Vulkan preflight (with --probe/--stream)\n"
        "  --verbose           enumerate all frame sizes and intervals\n"
        "  -h, --help          show this help\n"
        "  --version           show the version\n",
        NRVIEWER_VERSION, program);
}

bool parse_u32(std::string_view text, std::uint32_t& value) {
    const char* begin = text.data();
    const char* end = begin + text.size();
    auto result = std::from_chars(begin, end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

bool parse_args(int argc, char** argv, Options& options, std::string& error) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "-h" || argument == "--help") {
            options.help = true;
        } else if (argument == "--version") {
            options.version = true;
        } else if (argument == "--config") {
            if (++index >= argc) return error = "--config needs a path", false;
            options.config_path = argv[index];
        } else if (argument == "--device") {
            if (++index >= argc) return error = "--device needs a path", false;
            options.device = argv[index];
        } else if (argument == "--stream") {
            if (++index >= argc) return error = "--stream needs a frame count", false;
            if (!parse_u32(argv[index], options.stream_frames)) {
                return error = "--stream needs a non-negative integer", false;
            }
        } else if (argument == "--print-config") {
            options.print_config = true;
        } else if (argument == "--write-config") {
            options.write_config = true;
        } else if (argument == "--force") {
            options.force = true;
        } else if (argument == "--probe") {
            options.probe = true;
        } else if (argument == "--no-gpu") {
            options.gpu = false;
        } else if (argument == "--verbose") {
            options.verbose = true;
        } else {
            return error = std::format("unknown option: {}", argument), false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    std::string error;
    if (!parse_args(argc, argv, options, error)) {
        nrviewer::log::error("{}", error);
        print_usage(argv[0]);
        return 2;
    }
    if (options.help) {
        print_usage(argv[0]);
        return 0;
    }
    if (options.version) {
        std::cout << NRVIEWER_VERSION << '\n';
        return 0;
    }
    if (options.verbose) nrviewer::log::threshold = nrviewer::log::Level::Debug;

    const std::filesystem::path config_path =
        options.config_path.empty() ? nrviewer::Config::default_path()
                                    : options.config_path;

    bool missing = false;
    std::string load_error;
    auto config = nrviewer::Config::load(config_path, load_error, missing);
    if (!config) {
        nrviewer::log::error("config: {}", load_error);
        return 1;
    }
    if (missing) {
        nrviewer::log::info(
            "config {} not found; using defaults (--write-config to create)",
            config_path.string());
    }
    if (!options.device.empty()) config->capture.device = options.device;

    if (options.write_config) {
        std::string write_error;
        if (!config->write_default(config_path, options.force, write_error)) {
            nrviewer::log::error("{}", write_error);
            return 1;
        }
        std::cout << std::format("wrote {}\n", config_path.string());
        return 0;
    }
    if (options.print_config) {
        std::cout << config->to_toml();
        return 0;
    }
    if (!options.probe && options.stream_frames == 0) {
        nrviewer::App app(*config);
        return app.run();
    }

    std::cout << std::format("NRViewer {}\n", NRVIEWER_VERSION)
              << std::format("config: {}{}\n", config_path.string(),
                             missing ? " (defaults)" : "")
              << config->describe();

    const nrviewer::CaptureResult capture =
        nrviewer::probe_capture(config->capture.device, options.verbose);
    if (!capture.ok) {
        nrviewer::log::error("capture: {}", capture.error);
    }
    nrviewer::print_driver_status();

    bool gpu_ok = true;
    if (options.gpu) {
        gpu_ok = nrviewer::probe_vulkan();
        if (!gpu_ok) nrviewer::log::error("Vulkan preflight failed");
    }

    bool stream_ok = true;
    if (options.stream_frames > 0) {
        const nrviewer::CaptureResult stream = nrviewer::stream_capture(
            config->capture.device, options.stream_frames, config->capture.buffers,
            config->capture.format);
        if (!stream.ok) {
            nrviewer::log::error("stream: {}", stream.error);
            stream_ok = false;
        }
    }

    const bool ok = capture.ok && gpu_ok && stream_ok;
    std::cout << std::format("preflight: capture={} gpu={} stream={}\n",
                             capture.ok ? "ok" : "failed", gpu_ok ? "ok" : "failed",
                             stream_ok ? "ok" : "failed");
    return ok ? 0 : 1;
}
