// One-shot SDL2 boot chime player (webOS): synthesizes PCM off the UI thread, opens
// SDL_INIT_AUDIO solely for the startup chime, and closes/quits the audio subsystem
// automatically on finish, skip, exit or stream start.
#pragma once

#include <SDL2/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <thread>
#include <vector>

#include "application/boot_chime.hpp"
#include "ports/log_port.hpp"

namespace xs::audio {

class BootChimePlayer {
public:
    BootChimePlayer() = default;
    ~BootChimePlayer() { stop(); }

    BootChimePlayer(const BootChimePlayer &) = delete;
    BootChimePlayer &operator=(const BootChimePlayer &) = delete;

    void prepare() {
        if (failed_ || synth_started_ || dev_ != 0) return;
        synth_cancel_.store(false, std::memory_order_release);
        synth_ready_.store(false, std::memory_order_release);
        synth_ms_.store(0, std::memory_order_release);
        synth_started_ = true;
        synth_thread_ = std::thread([this] {
            const auto t0 = std::chrono::steady_clock::now();
            std::vector<int16_t> generated = application::synthesize_boot_chime_pcm(
                [this] { return synth_cancel_.load(std::memory_order_acquire); });
            const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - t0)
                                        .count();
            const uint32_t clamped_ms = static_cast<uint32_t>(std::clamp<int64_t>(
                elapsed_ms, 0, static_cast<int64_t>(std::numeric_limits<uint32_t>::max())));
            synth_ms_.store(clamped_ms, std::memory_order_release);
            if (!synth_cancel_.load(std::memory_order_acquire)) {
                pcm_ = std::move(generated);
            }
            synth_ready_.store(true, std::memory_order_release);
        });
    }

    // Non-blocking: returns false while PCM is still synthesizing on the background thread,
    // or true once playback is queued (or permanently failed so the intro never hangs).
    bool try_play() {
        if (failed_ || dev_ != 0) return true;
        if (!synth_started_) {
            prepare();
            return false;
        }
        if (!synth_ready_.load(std::memory_order_acquire)) return false;

        if (synth_thread_.joinable()) synth_thread_.join();
        const uint32_t synth_ms = synth_ms_.load(std::memory_order_acquire);
        synth_started_ = false;
        synth_ready_.store(false, std::memory_order_release);

        std::vector<int16_t> pcm = std::move(pcm_);
        pcm_.clear();
        pcm_.shrink_to_fit();
        if (pcm.empty()) return true;

        if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
            if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
                LOGW("audio", "Boot chime disabled (SDL_INIT_AUDIO failed): %s", SDL_GetError());
                failed_ = true;
                return true;
            }
            audio_init_ = true;
        }

        SDL_AudioSpec want{};
        want.freq = application::kBootChimeSampleRate;
        want.format = AUDIO_S16SYS;
        want.channels = application::kBootChimeChannels;
        want.samples = 1024;
        SDL_AudioSpec have{};
        dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
        if (dev_ == 0) {
            LOGW("audio", "Boot chime disabled (SDL_OpenAudioDevice failed): %s", SDL_GetError());
            failed_ = true;
            stop();
            return true;
        }
        if (SDL_QueueAudio(dev_, pcm.data(), static_cast<Uint32>(pcm.size() * sizeof(int16_t))) != 0) {
            LOGW("audio", "Boot chime queue failed: %s", SDL_GetError());
            stop();
            return true;
        }
        drain_grace_ms_ = application::compute_boot_chime_drain_grace_ms(
            have.size, have.freq, have.channels, static_cast<int>(SDL_AUDIO_BITSIZE(have.format) / 8));
        draining_ = false;
        drain_started_ = {};
        const char *driver = SDL_GetCurrentAudioDriver();
        const Uint32 queued = SDL_GetQueuedAudioSize(dev_);
        LOGI("audio",
             "Boot chime playing (synth=%u ms, driver=%s, %d Hz, %d ch, samples=%u, buf=%u B, queued=%u B)",
             synth_ms, driver ? driver : "unknown", have.freq, have.channels,
             static_cast<unsigned>(have.samples), static_cast<unsigned>(have.size),
             static_cast<unsigned>(queued));
        SDL_PauseAudioDevice(dev_, 0);
        return true;
    }

    void poll() {
        if (dev_ == 0) return;
        if (SDL_GetQueuedAudioSize(dev_) > 0) {
            draining_ = false;
            return;
        }
        // Keep device open across the hardware ring-buffer tail before teardown.
        const auto now = std::chrono::steady_clock::now();
        if (!draining_) {
            draining_ = true;
            drain_started_ = now;
            return;
        }
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - drain_started_).count();
        if (elapsed_ms >= static_cast<int64_t>(drain_grace_ms_)) stop();
    }

    void stop() {
        synth_cancel_.store(true, std::memory_order_release);
        if (synth_thread_.joinable()) synth_thread_.join();
        synth_started_ = false;
        synth_ready_.store(false, std::memory_order_release);
        pcm_.clear();
        pcm_.shrink_to_fit();
        draining_ = false;
        drain_started_ = {};
        drain_grace_ms_ = application::kBootChimeDefaultDrainGraceMs;

        if (dev_ != 0) {
            SDL_PauseAudioDevice(dev_, 1);
            SDL_ClearQueuedAudio(dev_);
            SDL_CloseAudioDevice(dev_);
            dev_ = 0;
        }
        if (audio_init_) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            audio_init_ = false;
        }
    }

    bool active() const { return dev_ != 0; }

private:
    std::thread synth_thread_;
    std::atomic<bool> synth_ready_{false};
    std::atomic<bool> synth_cancel_{false};
    std::atomic<uint32_t> synth_ms_{0};
    bool synth_started_ = false;
    std::vector<int16_t> pcm_;
    SDL_AudioDeviceID dev_ = 0;
    bool audio_init_ = false;
    bool failed_ = false;
    bool draining_ = false;
    uint32_t drain_grace_ms_ = application::kBootChimeDefaultDrainGraceMs;
    std::chrono::steady_clock::time_point drain_started_{};
};

}  // namespace xs::audio
