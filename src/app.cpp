#include "app.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <memory>
#include <string>
#include <thread>

#include "log.h"
#include "output/audio_player.h"
#include "output/capture_source.h"
#include "output/vulkan_renderer.h"
#include "output/wayland_window.h"

namespace nrviewer {

namespace {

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

App::App(Config config) : config_(std::move(config)) {}

App::~App() { stop(); }

void App::stop() {
    running_ = false;
    if (capture_thread_.joinable()) capture_thread_.join();
    if (audio_) {
        audio_->stop();
        audio_.reset();
    }
}

std::string App::info_text() const {
    std::shared_ptr<const VideoFrame> frame;
    {
        std::lock_guard lock(frame_mutex_);
        frame = latest_frame_;
    }

    std::string source = "waiting for signal";
    if (frame) {
        source = std::format("{}x{} {} {}", frame->width, frame->height,
                             fourcc_text(frame->fourcc),
                             frame->hdr ? "HDR PQ" : "SDR");
    }

    std::string mfg = "unavailable (DLSS-G not initialized)";
    if (mfg_available_) {
        mfg = mfg_mode_ == 0
                  ? (mfg_max_mode_ >= 2 ? "Disabled (G: 2X/3X)"
                                        : "Disabled (G: 2X)")
                  : std::format("{}X (DLSS-G)", mfg_mode_ + 1);
    }

    const std::string mode =
        mfg_mode_ == 0 ? "NATIVE" : std::format("MFG {}X", mfg_mode_ + 1);
    return std::format(
        "NRViewer 0.1\n"
        "mode: {}{}\n"
        "source: {}\n"
        "output: {}x{} {}\n"
        "fps: src {:.1f} -> out {:.1f}    render: {:.2f} ms\n"
        "audio: {:.0f}%{}    seq: {}\n"
        "mfg: {}\n"
        "state: {}\n"
        "keys: G gen  I info  9/0 vol  M mute  Space pause  F full  Q quit",
        mode,
        paused_ ? " (paused)" : "", source, output_width_, output_height_,
        hdr_output_ ? "HDR10" : "SDR", fps_, present_fps_, render_avg_ms_,
        volume_ * 100.0, muted_ ? " (muted)" : "", capture_sequence_, mfg,
        paused_ ? "PAUSED" : "playing");
}

void App::show_message(WaylandWindow& window, std::string text, double seconds) {
    message_ = std::move(text);
    message_until_ = std::chrono::steady_clock::now() +
                     std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                         std::chrono::duration<double>(seconds));
    window.show_osd(message_);
}

void App::update_osd(WaylandWindow& window) {
    const auto now = std::chrono::steady_clock::now();
    if (info_visible_ && now >= info_until_) {
        info_visible_ = false;
        if (message_.empty()) window.hide_osd();
    }
    if (!message_.empty() && now >= message_until_) {
        message_.clear();
        if (info_visible_) {
            info_updated_ = now;
            window.show_osd(info_text());
        } else {
            window.hide_osd();
        }
    }
    if (info_visible_ && message_.empty() &&
        now - info_updated_ >= std::chrono::seconds(1)) {
        info_updated_ = now;
        window.show_osd(info_text());
    }
}

void App::handle_key(KeyAction action, WaylandWindow& window) {
    log::info("key action {}", static_cast<int>(action));
    const auto now = std::chrono::steady_clock::now();
    if (info_visible_ && action != KeyAction::ToggleInfo &&
        action != KeyAction::Quit) {
        info_until_ = now + std::chrono::seconds(4);
    }
    switch (action) {
        case KeyAction::Quit:
            running_ = false;
            window.request_close();
            return;
        case KeyAction::Fullscreen:
            window.toggle_fullscreen();
            show_message(window, "Fullscreen", 1.0);
            return;
        case KeyAction::ToggleInfo:
            info_visible_ = !info_visible_;
            if (info_visible_) {
                info_updated_ = std::chrono::steady_clock::now();
                info_until_ = info_updated_ + std::chrono::seconds(4);
                window.show_osd(info_text());
            } else if (message_.empty()) {
                window.hide_osd();
            }
            return;
        case KeyAction::CycleMfg: {
            if (!mfg_available_ || renderer_ == nullptr || mfg_max_mode_ == 0) {
                show_message(window, "MFG unavailable: DLSS-G not initialized", 2.5);
                return;
            }
            mfg_mode_ = (mfg_mode_ + 1) % (mfg_max_mode_ + 1);
            renderer_->set_mfg_mode(mfg_mode_);
            const std::string label =
                mfg_mode_ == 0 ? "MFG: Disabled"
                               : std::format("MFG: {}X", mfg_mode_ + 1);
            show_message(window, label, 1.5);
            if (info_visible_) {
                info_updated_ = std::chrono::steady_clock::now();
                window.show_osd(info_text());
            }
            return;
        }
        case KeyAction::VolumeDown:
        case KeyAction::VolumeUp: {
            const double step = action == KeyAction::VolumeUp ? 0.05 : -0.05;
            volume_ = std::clamp(volume_ + step, 0.0, 1.0);
            if (volume_ > 0.0) muted_ = false;
            if (audio_) audio_->set_volume(volume_);
            show_message(window, std::format("Volume: {:.0f}%", volume_ * 100.0),
                         1.2);
            return;
        }
        case KeyAction::Mute:
            muted_ = !muted_;
            if (muted_) {
                saved_volume_ = volume_ > 0.0 ? volume_ : saved_volume_;
                if (audio_) audio_->set_volume(0.0);
                show_message(window, "Mute: on", 1.2);
            } else {
                volume_ = saved_volume_ > 0.0 ? saved_volume_ : 0.3;
                if (audio_) audio_->set_volume(volume_);
                show_message(window, std::format("Volume: {:.0f}%", volume_ * 100.0),
                             1.2);
            }
            return;
        case KeyAction::Pause:
            paused_ = !paused_;
            show_message(window, paused_ ? "Paused" : "Playing", 1.2);
            if (info_visible_) {
                info_updated_ = std::chrono::steady_clock::now();
                window.show_osd(info_text());
            }
            return;
    }
}

void App::capture_loop() {
    CaptureSource source(config_.capture.device, config_.capture.format,
                         config_.capture.buffers, config_.capture.decimate);
    std::string error;
    if (!source.open(error)) {
        log::error("capture: {}", error);
        capture_failed_ = true;
        running_ = false;
        return;
    }

    while (running_) {
        VideoFrame frame;
        const CaptureStatus status = source.read(frame, 100, error);
        if (status == CaptureStatus::Error) {
            log::error("capture: {}", error);
            capture_failed_ = true;
            running_ = false;
            break;
        }
        if (status == CaptureStatus::Timeout ||
            status == CaptureStatus::Skipped) {
            continue;
        }

        auto shared = std::make_shared<VideoFrame>(std::move(frame));
        {
            std::lock_guard lock(frame_mutex_);
            latest_frame_ = std::move(shared);
            ++latest_sequence_;
        }
    }
    source.close();
}

int App::run() {
    volume_ = config_.audio.volume;
    saved_volume_ = volume_;

    WaylandWindow window;
    std::string error;
    if (!window.create(config_.display.output, config_.display.fullscreen, error)) {
        log::error("wayland: {}", error);
        return 1;
    }
    window.set_key_handler(
        [this, &window](KeyAction action) { handle_key(action, window); });

    // Wait for the compositor's first configure so the swapchain extent exists.
    for (int attempt = 0; attempt < 100 && !window.configured() &&
                            !window.should_close();
         ++attempt) {
        window.poll_events(50);
    }
    if (window.should_close()) return 0;
    if (!window.configured()) {
        log::error("wayland: no configure event");
        return 1;
    }
    if (config_.display.fullscreen) {
        // Let the compositor send the final fullscreen configure instead of
        // creating the first swapchain at the tiled size.
        for (int attempt = 0; attempt < 20 && !window.should_close(); ++attempt) {
            window.poll_events(20);
        }
    }
    if (config_.neural.enabled && config_.neural.backend != "off") {
        log::warn("neural: backend {} is configured but not wired yet",
                  config_.neural.backend);
    }
    capture_thread_ = std::thread([this] { capture_loop(); });

    std::shared_ptr<const VideoFrame> first_frame;
    for (int attempt = 0; attempt < 200 && !capture_failed_ &&
                            !window.should_close();
         ++attempt) {
        window.poll_events(10);
        {
            std::lock_guard lock(frame_mutex_);
            first_frame = latest_frame_;
        }
        if (first_frame) break;
    }
    if (window.should_close()) {
        stop();
        return 0;
    }
    if (capture_failed_) {
        stop();
        return 1;
    }

    bool want_hdr = config_.display.hdr == "on";
    if (config_.display.hdr == "auto" && first_frame) {
        want_hdr = first_frame->hdr;
    }

    VulkanRenderer renderer;
    renderer_ = &renderer;
    const bool enable_mfg = config_.mfg.backend != "off";
    if (!renderer.initialize(window.display(), window.surface(), want_hdr,
                              enable_mfg, error)) {
        log::error("vulkan: {}", error);
        renderer_ = nullptr;
        stop();
        return 1;
    }
    if (!renderer.resize(window.width(), window.height(), error)) {
        log::error("swapchain: {}", error);
        renderer_ = nullptr;
        stop();
        return 1;
    }
    if (first_frame && !renderer.prepare_source(first_frame->width,
                                                first_frame->height, error)) {
        log::error("mfg: {}", error);
    }
    mfg_available_ = renderer.mfg_available();
    mfg_max_mode_ = renderer.mfg_max_mode();
    if (mfg_available_ && mfg_max_mode_ > 0 && config_.mfg.mode == "fixed") {
        const int requested = std::clamp<int>(
            static_cast<int>(config_.mfg.multiplier) - 1, 1, mfg_max_mode_);
        mfg_mode_ = requested;
        renderer.set_mfg_mode(mfg_mode_);
    }
    log::info("window: {}x{} hdr={} mfg={}", window.width(), window.height(),
              renderer.hdr_output() ? "yes" : "no",
              mfg_available_ ? "available" : "unavailable");
    output_width_ = window.width();
    output_height_ = window.height();
    hdr_output_ = renderer.hdr_output();

    audio_ = std::make_unique<AudioPlayer>(config_.audio);
    if (!audio_->start(error)) {
        log::warn("audio: {}", error);
        audio_.reset();
    } else {
        audio_->set_volume(volume_);
    }

    show_message(window,
                 "NRViewer — G gen  I info  9/0 vol  M mute  Space pause  F full  Q quit",
                 4.0);

    std::uint64_t last_sequence = 0;
    auto stats_start = std::chrono::steady_clock::now();
    std::uint64_t stats_start_frames = 0;
    std::uint64_t stats_start_presents = renderer.frames_presented();
    std::uint64_t loops = 0;
    std::uint64_t render_calls = 0;
    double poll_total_ms = 0.0;
    double poll_max_ms = 0.0;
    double render_total_ms = 0.0;
    double render_max_ms = 0.0;
    bool fatal = false;

    const auto elapsed_ms = [](auto begin, auto end) {
        return std::chrono::duration<double, std::milli>(end - begin).count();
    };

    while (running_ && !window.should_close()) {
        const auto poll_begin = std::chrono::steady_clock::now();
        window.poll_events(10);
        const auto poll_end = std::chrono::steady_clock::now();
        const double poll_ms = elapsed_ms(poll_begin, poll_end);
        poll_total_ms += poll_ms;
        poll_max_ms = std::max(poll_max_ms, poll_ms);
        ++loops;

        if (renderer.swapchain_dirty() || window.width() != renderer.width() ||
            window.height() != renderer.height()) {
            if (!renderer.resize(window.width(), window.height(), error)) {
                log::error("swapchain: {}", error);
                fatal = true;
                break;
            }
            output_width_ = renderer.width();
            output_height_ = renderer.height();
        }

        std::shared_ptr<const VideoFrame> frame;
        std::uint64_t sequence = 0;
        {
            std::lock_guard lock(frame_mutex_);
            frame = latest_frame_;
            sequence = latest_sequence_;
        }
        capture_sequence_ = sequence;
        if (frame && sequence != last_sequence && !paused_) {
            const auto render_begin = std::chrono::steady_clock::now();
            const bool ok = renderer.render(*frame, error);
            const auto render_end = std::chrono::steady_clock::now();
            const double render_ms = elapsed_ms(render_begin, render_end);
            render_total_ms += render_ms;
            render_max_ms = std::max(render_max_ms, render_ms);
            ++render_calls;
            if (!ok) {
                log::error("render: {}", error);
                fatal = true;
                break;
            }
            mfg_available_ = renderer.mfg_available();
            mfg_max_mode_ = renderer.mfg_max_mode();
            if (mfg_mode_ > mfg_max_mode_) mfg_mode_ = mfg_max_mode_;
            last_sequence = sequence;
            ++rendered_;
        }

        update_osd(window);
        const auto now = std::chrono::steady_clock::now();
        if (now - stats_start >= std::chrono::seconds(5)) {
            const double seconds =
                std::chrono::duration<double>(now - stats_start).count();
            const double fps = double(rendered_ - stats_start_frames) / seconds;
            const double present_fps = double(
                renderer.frames_presented() - stats_start_presents) / seconds;
            render_avg_ms_ =
                render_calls ? render_total_ms / double(render_calls) : 0.0;
            fps_ = fps;
            present_fps_ = present_fps;
            log::info(
                "stats: source={} sourceFps={:.2f} presents={} presentFps={:.2f} "
                "mfgMode={} captureSeq={} loops={} pollAvg={:.2f} pollMax={:.2f} "
                "renderCalls={} renderAvg={:.2f} renderMax={:.2f}",
                rendered_, fps, renderer.frames_presented(), present_fps,
                mfg_mode_, capture_sequence_, loops, poll_total_ms / double(loops),
                poll_max_ms, render_calls, render_avg_ms_, render_max_ms);
            stats_start = now;
            stats_start_frames = rendered_;
            stats_start_presents = renderer.frames_presented();
            loops = 0;
            render_calls = 0;
            poll_total_ms = 0.0;
            poll_max_ms = 0.0;
            render_total_ms = 0.0;
            render_max_ms = 0.0;
        }
    }

    running_ = false;
    stop();
    renderer_ = nullptr;
    renderer.shutdown();
    if (capture_failed_) {
        log::error("playback ended because capture failed");
        return 1;
    }
    return fatal ? 1 : 0;
}

}  // namespace nrviewer
