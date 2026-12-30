# platforms/tizen/AGENTS.md

Samsung Tizen 5.5+ WASM `.wgt` platform group (`xc_platform_tizen`, `xcloud-tizen`) built
with Samsung Emscripten 1.39.4.7 fastcomp.

## Invariants

- **Zero `i64.atomic.*` opcodes**: Chromium 69 ARM32 V8 rejects 64-bit WASM atomics. Use
  `packages/storage/src/platform/atomic64.hpp`; enforced by `ci/scripts/check-hygiene.sh` and
  `release/scripts/build-tizen.sh` (`wasm-dis` gate).
- **Zero `thread_local`**: Emscripten 1.39 fastcomp collapses `thread_local` into
  process-global storage; enforced by `ci/scripts/check-hygiene.sh`.
- **Chromium 69 ES2018 JS only**: `platforms/tizen/app/platform.js` and `tizen_runtime.js`
  must pass `ci/scripts/check-tizen-js-es2018.py` (no `?.`, `??`, `globalThis`, `replaceAll`).
- **EMSS deferred open & recovery**: wait for first accepted-epoch IDR+SPS before `AddTrack`
  + `Open`; pass `0` for steady-state `ElementaryMediaPacket` width/height/fps; always call
  `media_.Pause()` before `source_->Close()` (Tizen 5.5 returns error `21` otherwise) and
  `SetSrc(nullptr)` before destroying `source_`.
- **Transparency & keys**: keep `SDL_GL_ALPHA_SIZE=8` and transparent HTML/canvas layers so
  `#xc-video` (`z-index: 0`) shows through. Register only optional remote keys (never
  Return/Exit/arrows/Enter).
- **Version & privileges**: read Tizen version via `tizen.systeminfo.getCapability(...)`,
  never `webapis.productinfo.getVersion()`. Keep privilege
  `http://developer.samsung.com/privilege/productinfo`.
