# AGENTS.md - OpenXCloud

Source of truth for AI coding agents and contributors. Read the closest scoped `AGENTS.md`
before editing a package or platform directory.

## Project identity

OpenXCloud is an **independent, non-commercial hobby/community project** delivering native
C++17 Xbox Cloud Gaming and Remote Play on smart TVs (LG webOS 3.5-11.x, Samsung Tizen 5.5+,
Android / Android TV API 21-36) with zero browser UI and zero telemetry. Not affiliated with
or endorsed by Microsoft/Xbox, LG/webOS, Samsung/Tizen, or Google/Android; compatibility
references are nominative only. Brand rules live in `brand/README.md`.

## Repository layout

| Path | Ownership |
|---|---|
| `packages/core/` | Pure C++17 domain, ports, application policy (zero OS/SDL/JSON/threads/clocks) |
| `packages/{xbox,webrtc,cast,companion,storage,ui,shell}/` | Platform-neutral adapters, SDL2 UI, and TV shell (`packages/shell/` has zero platform headers) |
| `platforms/{webos,tizen,android,cast-receiver,host}/` | Platform composition roots, OS adapters, manifests, Cast receiver, host/preview tools |
| `e2e/{tizen,android,cast,preview,diagnostics}/` | Container E2E harnesses, deterministic UI preview renderer, local TV diagnostics CLI |
| `release/scripts/`, `homebrew/` | Packaging (`build-{webos,tizen,android}.sh`), release prep, webOS Homebrew metadata |
| `ci/{scripts,patches,containers}/` | Boundary/hygiene/routing gates, dependency patches, Podman workbenches |
| `docs/` | `ARCHITECTURE.md`, `PLATFORM_CONTRACTS.md`, `DIAGNOSTICS.md`, `SEMVER.md`, `SCREENSHOTS.md` |

## Commands (run from repo root)

| Purpose | Command |
|---|---|
| Verify host toolchain and `third_party/install-host` | `make doctor` |
| Core boundary guard + mechanical hygiene gate | `make boundaries` |
| Incremental CMake/Ninja/CTest host C++ suites | `make test` |
| Full host gate (`boundaries` + `test` + Python suites) | `make check` |
| ASan+UBSan and TSan protocol/concurrency suites | `make test-san` |
| Deterministic 1080p + 720p UI preview renders | `make preview` |
| Platform builds (webOS / Tizen / Android) | `release/scripts/build-{webos,tizen,android}.sh "$(cat VERSION)"` |

## Engineering bar (0 bloat / 0 rot / 0 slop / 0 em dashes)

- **ISO C++17 only (`-Wall -Wextra -Werror`)**: portable across Linux, Windows, and Apple
  toolchains without speculative stubs. RAII-first, value semantics, explicit ownership, no
  raw owning `new`/`delete`, no exceptions as control flow, no iostreams in hot paths.
- **Naming**: name files and types after the concrete domain concept; never `utils`,
  `helpers`, `common`, or `misc`.
- **Line justification**: every added or edited line must carry behavior, invariant, wiring,
  or workflow value. Delete dead code and stale docs instead of layering wrappers.
- **Determinism & thread safety**: inject clocks/randomness in pure logic; never block the
  main/UI thread on I/O, network calls under mutex, or blocking `.join()`; bound all queues,
  threads, and caches for legacy TVs.
- **No U+2014 em dashes** in any tracked file; **no AI `Co-Authored-By`** trailers. Enforced
  by `make boundaries` (`ci/scripts/check-hygiene.sh`).
- **Tests**: add deterministic host tests on real production code only where silent
  regression is costly (parsers, state/navigation policy, concurrency, security boundaries);
  never test copy, constants, or trivial wiring.
- **Honest hardware scope**: real TV/device behavior (NDL/SS4S, evdev, Bluetooth2, EMSS,
  AMediaCodec, AAudio, physical Cast) must be verified on hardware or explicitly reported as
  not hardware-tested. Report only commands actually run.
- **Security & privacy**: never commit tokens, emails, private IPs, cert CN/serials, raw
  logs/screenshots, `build/`, `third_party/`, `conf/`, or `.local/`. Update checks are
  notify-only and read fixed channel URLs (`docs/SEMVER.md`). UI strings go through
  `xs::i18n::tr("...")`.

## Scoped AGENTS.md guides

- `packages/core/AGENTS.md`: pure C++17 core, determinism, `FeatureFlags`
- `packages/cast/AGENTS.md` & `platforms/cast-receiver/AGENTS.md`: CASTV2, CAF v3, Route B/A
- `packages/shell/AGENTS.md`: main-thread responsiveness, lock discipline, focus/D-pad parity
- `packages/xbox/AGENTS.md` & `packages/webrtc/AGENTS.md`: Xbox wire & WebRTC/RTCP invariants
- `platforms/webos/AGENTS.md`: webOS 4.10/5+/11.2 parity, `< 5 MB` IPK, 22-texture cap
- `platforms/tizen/AGENTS.md`: Emscripten 1.39.4.7, zero `i64.atomic`/`thread_local`, EMSS
- `platforms/android/AGENTS.md`: `minSdk 21`, zero AndroidX/Play Services, `dlsym`, `MulticastLock`
