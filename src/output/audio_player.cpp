#include "output/audio_player.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include <alsa/asoundlib.h>

#include "log.h"

namespace nrviewer {

namespace {

void silent_alsa_error(const char*, int, const char*, int, const char*, ...) {}

bool configure_pcm(snd_pcm_t* pcm, unsigned channels, unsigned rate,
                   snd_pcm_hw_params_t* params) {
    int result = snd_pcm_hw_params_any(pcm, params);
    if (result < 0) return false;
    result = snd_pcm_hw_params_set_access(pcm, params,
                                          SND_PCM_ACCESS_RW_INTERLEAVED);
    if (result < 0) return false;
    result = snd_pcm_hw_params_set_format(pcm, params, SND_PCM_FORMAT_S16_LE);
    if (result < 0) return false;
    result = snd_pcm_hw_params_set_channels(pcm, params, channels);
    if (result < 0) return false;
    unsigned actual_rate = rate;
    result = snd_pcm_hw_params_set_rate_near(pcm, params, &actual_rate, nullptr);
    if (result < 0) return false;
    snd_pcm_uframes_t period = 256;
    result = snd_pcm_hw_params_set_period_size_near(pcm, params, &period, nullptr);
    if (result < 0) return false;
    snd_pcm_uframes_t buffer = period * 4;
    result = snd_pcm_hw_params_set_buffer_size_near(pcm, params, &buffer);
    if (result < 0) return false;
    result = snd_pcm_hw_params(pcm, params);
    return result >= 0;
}

std::string pcm_error(int result) {
    return std::string(snd_strerror(result));
}

}  // namespace

AudioPlayer::AudioPlayer(AudioConfig config)
    : config_(std::move(config)), volume_(config_.volume) {}

void AudioPlayer::set_volume(double volume) {
    volume_.store(std::clamp(volume, 0.0, 1.0));
}

AudioPlayer::~AudioPlayer() { stop(); }

bool AudioPlayer::start(std::string& error) {
    if (config_.backend == "none") {
        log::info("audio: disabled by config");
        return true;
    }
    if (running_) return true;

    snd_lib_error_set_handler(silent_alsa_error);
    const std::string capture_device =
        config_.alsa_device.empty() ? "hw:0" : config_.alsa_device;
    snd_pcm_t* capture = nullptr;
    snd_pcm_t* playback = nullptr;
    snd_pcm_hw_params_t* capture_params = nullptr;
    snd_pcm_hw_params_t* playback_params = nullptr;

    int result = snd_pcm_open(&capture, capture_device.c_str(),
                              SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (result < 0) {
        error = std::format("audio capture {}: {}", capture_device,
                            pcm_error(result));
        return false;
    }
    result = snd_pcm_open(&playback, "default", SND_PCM_STREAM_PLAYBACK,
                          SND_PCM_NONBLOCK);
    if (result < 0) {
        error = std::format("audio playback default: {}", pcm_error(result));
        snd_pcm_close(capture);
        return false;
    }

    snd_pcm_hw_params_alloca(&capture_params);
    snd_pcm_hw_params_alloca(&playback_params);
    if (!configure_pcm(capture, 2, 48000, capture_params) ||
        !configure_pcm(playback, 2, 48000, playback_params)) {
        error = "audio: cannot configure 48 kHz stereo S16";
        snd_pcm_close(playback);
        snd_pcm_close(capture);
        return false;
    }

    log::info("audio: {} capture -> default playback, 48 kHz stereo", capture_device);
    running_ = true;
    thread_ = std::thread([this, capture, playback] {
        std::array<std::int16_t, 480 * 2> buffer{};
        std::uint64_t read_frames = 0;
        std::uint64_t written_frames = 0;
        std::uint64_t underruns = 0;
        auto last_log = std::chrono::steady_clock::now();

        while (running_) {
            const int wait = snd_pcm_wait(capture, 100);
            if (wait < 0 && wait != -EAGAIN) {
                log::warn("audio capture wait: {}", pcm_error(wait));
                break;
            }
            const snd_pcm_sframes_t got =
                snd_pcm_readi(capture, buffer.data(), 480);
            if (got == -EAGAIN) continue;
            if (got < 0) {
                const int recovered = snd_pcm_recover(capture, int(got), 0);
                if (recovered < 0) {
                    log::warn("audio capture: {}", pcm_error(int(got)));
                    break;
                }
                continue;
            }
            read_frames += std::uint64_t(got);

            const double gain = volume_.load();
            if (gain < 0.999) {
                for (snd_pcm_sframes_t index = 0; index < got * 2; ++index) {
                    buffer[std::size_t(index)] = static_cast<std::int16_t>(
                        double(buffer[std::size_t(index)]) * gain);
                }
            }

            snd_pcm_sframes_t offset = 0;
            while (offset < got && running_) {
                const snd_pcm_sframes_t wrote = snd_pcm_writei(
                    playback, buffer.data() + offset * 2,
                    static_cast<snd_pcm_uframes_t>(got - offset));
                if (wrote == -EAGAIN) {
                    snd_pcm_wait(playback, 20);
                    continue;
                }
                if (wrote < 0) {
                    const int recovered = snd_pcm_recover(playback, int(wrote), 0);
                    if (recovered < 0) {
                        log::warn("audio playback: {}", pcm_error(int(wrote)));
                        running_ = false;
                        break;
                    }
                    ++underruns;
                    continue;
                }
                offset += wrote;
                written_frames += std::uint64_t(wrote);
            }

            const auto now = std::chrono::steady_clock::now();
            if (now - last_log >= std::chrono::seconds(5)) {
                log::info("audio: read={} written={} underruns={}", read_frames,
                          written_frames, underruns);
                last_log = now;
            }
        }

        snd_pcm_drop(playback);
        snd_pcm_drop(capture);
        snd_pcm_close(playback);
        snd_pcm_close(capture);
        running_ = false;
    });
    return true;
}

void AudioPlayer::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

}  // namespace nrviewer
