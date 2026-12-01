#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "config.h"

namespace nrviewer {

class AudioPlayer {
  public:
    explicit AudioPlayer(AudioConfig config);
    ~AudioPlayer();

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    bool start(std::string& error);
    void stop();
    void set_volume(double volume);
    bool running() const { return running_; }

  private:
    void loop();

    AudioConfig config_;
    std::atomic<bool> running_{false};
    std::atomic<double> volume_{0.3};
    std::thread thread_;
};

}  // namespace nrviewer
