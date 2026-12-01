#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "config.h"
#include "output/video_frame.h"
#include "output/wayland_window.h"

namespace nrviewer {

class AudioPlayer;
class VulkanRenderer;

class App {
  public:
    explicit App(Config config);
    ~App();

    int run();

  private:
    void capture_loop();
    void stop();
    void handle_key(KeyAction action, WaylandWindow& window);
    void show_message(WaylandWindow& window, std::string text, double seconds);
    void update_osd(WaylandWindow& window);
    std::string info_text() const;

    Config config_;
    std::atomic<bool> running_{true};
    std::atomic<bool> capture_failed_{false};
    std::thread capture_thread_;
    std::unique_ptr<AudioPlayer> audio_;
    VulkanRenderer* renderer_ = nullptr;
    mutable std::mutex frame_mutex_;
    std::shared_ptr<const VideoFrame> latest_frame_;
    std::uint64_t latest_sequence_ = 0;
    std::uint64_t rendered_ = 0;
    std::uint64_t capture_sequence_ = 0;
    double fps_ = 0.0;
    double present_fps_ = 0.0;
    double render_avg_ms_ = 0.0;
    double volume_ = 0.30;
    double saved_volume_ = 0.30;
    bool info_visible_ = false;
    bool paused_ = false;
    bool muted_ = false;
    bool mfg_available_ = false;
    int mfg_mode_ = 0;
    int mfg_max_mode_ = 0;
    bool hdr_output_ = false;
    std::uint32_t output_width_ = 0;
    std::uint32_t output_height_ = 0;
    std::string message_;
    std::chrono::steady_clock::time_point message_until_{};
    std::chrono::steady_clock::time_point info_updated_{};
    std::chrono::steady_clock::time_point info_until_{};
};

}  // namespace nrviewer
