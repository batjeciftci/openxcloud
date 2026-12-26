// One-shot SDL2 boot chime player (webOS): synthesizes PCM off the UI thread, opens
// SDL_INIT_AUDIO solely for the startup chime, and closes/quits the audio subsystem
// automatically on finish, skip, exit or stream start.
#pragma once

#include <SDL2/SDL.h>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include "core/application/boot_chime.hpp"
#include "core/ports/log_port.hpp"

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
        synth_started_ = true;
        synth_thread_ = std::thread([this] {
            std::vector<int16_t> generated = application::synthesize_boot_chime_pcm(
                [this] { return synth_cancel_.load(std::memory_order_acquire); });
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
        synth_started_ = false;
        synth_ready_.store(false, std::memory_order_release);

        std::vector<int16_t> pcm = std::move(pcm_);
        pcm_.clear();
        pcm_.shrink_to_fit();
        if (pcm.empty()) return true;

        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            LOGW("audio", "Boot chime disabled (SDL_INIT_AUDIO failed): %s", SDL_GetError());
            failed_ = true;
            return true;
        }
        audio_init_ = true;

        SDL_AudioSpec want{};
        want.freq = application::kBootChimeSampleRate;
        want.format = AUDIO_S16SYS;
        want.channels = application::kBootChimeChannels;
        want.samples = 1024;
        SDL_AudioSpec have{};
        dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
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
        SDL_PauseAudioDevice(dev_, 0);
        return true;
    }

    void poll() {
        if (dev_ == 0) return;
        if (SDL_GetQueuedAudioSize(dev_) == 0) stop();
    }

    void stop() {
        synth_cancel_.store(true, std::memory_order_release);
        if (synth_thread_.joinable()) synth_thread_.join();
        synth_started_ = false;
        synth_ready_.store(false, std::memory_order_release);
        pcm_.clear();
        pcm_.shrink_to_fit();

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
    bool synth_started_ = false;
    std::vector<int16_t> pcm_;
    SDL_AudioDeviceID dev_ = 0;
    bool audio_init_ = false;
    bool failed_ = false;
};

}  // namespace xs::audio
