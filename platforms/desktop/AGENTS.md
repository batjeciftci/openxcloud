# AGENTS.md - platforms/desktop

Cross-OS Native Desktop (Linux & Steam Deck, macOS arm64/x86_64, Windows x86_64;
`XC_TARGET_PLATFORM=desktop`) composition root and adapters.

## Architecture invariants

- **Single-surface video underlay**: Desktop does not rely on a separate hardware video plane
  behind transparent SDL alpha. `Ui::set_video_underlay_hook()` routes `Ui::clear({0, 0, 0, 0})`
  (fullscreen gameplay and overlays) and `Ui::clear_rect_transparent()` (rounded PiP box) to
  `DesktopMediaSink::render_video()`.
- **Frame-driven wakeup**: `FfmpegVideoDecoder::decode()` publishes the latest CPU frame under
  leaf lock `frame_mutex_` (overwriting unpresented frames to prevent VSync stalls) and fires
  `App::mark_video_frame_ready()` (coalesced `SDL_USEREVENT` via `ui_wake_pending_`). Never touch
  `SDL_Texture` or `SDL_Renderer` from any background thread.
- **FFmpeg 6/7/8 API hygiene & per-OS HW probe**: Never use deprecated/removed APIs
  (`avcodec_close()`). Always free with `avcodec_free_context()`, `av_buffer_unref()`,
  `av_frame_free()`, `av_packet_free()`, and `sws_freeContext()`. Probe order per OS:
  Linux `VAAPI -> VDPAU -> CUDA -> Software`, Windows `D3D11VA -> DXVA2 -> CUDA -> Software`,
  macOS `VideoToolbox -> Software` (`XC_DESKTOP_SW_DECODE=1` forces software); runtime HW failure
  falls back to software at most once per session via
  `DesktopMediaSinkPolicy::request_software_fallback()`.
- **Lock-free SDL2 audio callback**: `DesktopAudioEngine::render_callback()` runs strictly
  lock-free and allocation-free with 3 ms linear fade-out/fade-in on underrun and trim.
  `SDL_AUDIODEVICEREMOVED` closes and lazily reopens the default output device.
- **Display mode, HiDPI & shortcuts**: `supports_display_mode = true` exposes Windowed/Fullscreen
  in Settings -> Audio & video; startup honors CLI (`--fullscreen` / `--windowed`) > persisted
  `display_mode` / Steam Gaming Mode (`SteamDeck=1`, `SteamGamepadUI=1`,
  `GAMESCOPE_WAYLAND_DISPLAY`). `F11` and `Alt+Enter` toggle borderless fullscreen on any screen;
  `F8` toggles the virtual Xbox keyboard controller (`DesktopKeyboardPad`, active only during
  gameplay so shell/search typing and `F1`/`Tab` stay untouched, auto-releasing on focus loss
  or menu open). Windows embeds a Per-Monitor-V2 DPI manifest + runtime `SetProcessDpiAwarenessContext`.
- **Security & credential store**: `open_url()` validates `https://` URLs via `is_valid_https_url()`
  (Linux double-fork + `execve` `xdg-open`, macOS `posix_spawn` `/usr/bin/open`, Windows
  `ShellExecuteW`; never `system()`). `DesktopSecureStorage` protects `tokens.json` with Win32
  DPAPI on Windows and 0600 atomic `FileStorage` by default on Linux and ad-hoc signed macOS
  (opt-in `XC_DESKTOP_KEYCHAIN=1` enables macOS Security.framework Keychain or Linux `dlopen("libsecret-1.so.0")`),
  migrating legacy plain token files transparently and falling back safely when unavailable.
- **Boundary rules**: Pure policy in `desktop_media_sink_policy.hpp`, `desktop_platform_info.*`,
  `desktop_keyboard_pad.hpp`, `desktop_secure_storage.hpp`, and `desktop_video_upscaler_policy.hpp`
  stays free of FFmpeg/SDL/OpenGL/OS headers so all Desktop host test suites always run in
  `make test` and `make test-san`.
- **GPU upscaling & Linux VA-API zero-copy**: `DesktopVideoUpscaler` dynamically loads OpenGL/GLES
  entry points via `SDL_GL_GetProcAddress` (zero link-time GL libs), compiles clean-room AMD FSR 1.0
  (EASU + RCAS) and standalone RCAS shaders, flushes SDL before drawing, saves/restores GL state,
  and fails closed to `SDL_RenderCopy` when non-GL or unavailable. On Linux EGL contexts,
  `FfmpegVideoDecoder` maps VA-API surfaces to `AV_PIX_FMT_DRM_PRIME` and binds Y (`R8`) / UV (`GR88`)
  via `eglCreateImageKHR` + `glEGLImageTargetTexture2DOES` without CPU copies, falling back to
  `av_hwframe_transfer_data` on GLX or error. On Windows/macOS, startup hints
  `SDL_HINT_RENDER_DRIVER=opengl` only when persisted `video_upscaling > 0`, keeping `Off` on
  native Metal/D3D11.
