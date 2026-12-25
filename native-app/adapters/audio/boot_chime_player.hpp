// One-shot SDL2 boot chime player (webOS): opens SDL_INIT_AUDIO solely for the startup chime
// and closes/quits the audio subsystem automatically on finish, skip, exit or stream start.
#pragma once

#include <SDL2/SDL.h>

#include <cstdint>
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

    void play() {
        stop();
        if (failed_) return;
        const std::vector<int16_t> pcm = application::synthesize_boot_chime_pcm();
        if (pcm.empty()) return;

        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            LOGW("audio", "Boot chime disabled (SDL_INIT_AUDIO failed): %s", SDL_GetError());
            failed_ = true;
            return;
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
            return;
        }
        if (SDL_QueueAudio(dev_, pcm.data(), static_cast<Uint32>(pcm.size() * sizeof(int16_t))) != 0) {
            LOGW("audio", "Boot chime queue failed: %s", SDL_GetError());
            stop();
            return;
        }
        SDL_PauseAudioDevice(dev_, 0);
    }

    void poll() {
        if (dev_ == 0) return;
        if (SDL_GetQueuedAudioSize(dev_) == 0) stop();
    }

    void stop() {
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
    SDL_AudioDeviceID dev_ = 0;
    bool audio_init_ = false;
    bool failed_ = false;
};

}  // namespace xs::audio
