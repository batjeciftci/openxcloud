# AGENTS.md - platforms/desktop

Linux Desktop & Steam Deck (`XC_TARGET_PLATFORM=desktop`) composition root and adapters.

## Architecture invariants

- **Single-surface video underlay**: Desktop does not rely on a separate hardware video plane
  behind transparent SDL alpha. `Ui::set_video_underlay_hook()` routes `Ui::clear({0, 0, 0, 0})`
  (fullscreen gameplay and overlays) and `Ui::clear_rect_transparent()` (rounded PiP box) to
  `DesktopMediaSink::render_video()`.
- **Frame-driven wakeup**: `FfmpegVideoDecoder::decode()` publishes the latest CPU frame under
  leaf lock `frame_mutex_` (overwriting unpresented frames to prevent VSync stalls) and fires
  `App::mark_video_frame_ready()` (coalesced `SDL_USEREVENT` via `ui_wake_pending_`). Never touch
  `SDL_Texture` or `SDL_Renderer` from any background thread.
- **FFmpeg 6/7/8 API hygiene**: Never use deprecated/removed APIs (`avcodec_close()`). Always
  free with `avcodec_free_context()`, `av_buffer_unref()`, `av_frame_free()`, `av_packet_free()`,
  and `sws_freeContext()`. Probe `VAAPI -> VDPAU -> CUDA -> Software` (`XC_DESKTOP_SW_DECODE=1` forces
  software); runtime HW failure falls back to software at most once per session via
  `DesktopMediaSinkPolicy::request_software_fallback()`.
- **Lock-free SDL2 audio callback**: `DesktopAudioEngine::render_callback()` runs strictly
  lock-free and allocation-free with 3 ms linear fade-out/fade-in on underrun and trim.
  `SDL_AUDIODEVICEREMOVED` closes and lazily reopens the default output device.
- **Startup & shortcuts**: 1280x720 resizable HiDPI window on desktop; auto borderless fullscreen
  when Steam Gaming Mode is detected (`SteamDeck=1`, `SteamGamepadUI=1`, or non-empty
  `GAMESCOPE_WAYLAND_DISPLAY`) or `--fullscreen` is passed; `F11` and `Alt+Enter` toggle
  borderless fullscreen on any screen without leaking `Confirm`/`kA` into the shell or stream.
- **Security**: `open_url()` validates `https://` URLs via `is_valid_https_url()` and launches
  `xdg-open` via double-`fork()` + `execvp()` (never `system()`). Config dir uses `0700`.
- **Boundary rules**: Pure policy in `desktop_media_sink_policy.hpp` and `desktop_platform_info.*`
  must stay free of FFmpeg/SDL/OS headers so `test_desktop_media_sink` and `test_desktop_platform`
  always run in `make test` and `make test-san`.
