# packages/core/AGENTS.md

Pure C++17 domain, ports, and application policy (`xc_core`). Enforced by
`ci/scripts/check-core-boundaries.sh` (`make boundaries`).

## Invariants

- **Zero external or OS dependencies**: no SDL, NDL/SS4S, curl, OpenSSL, `libdatachannel`,
  `nlohmann/json`, POSIX/OS headers, `<filesystem>`, `<thread>`, `<chrono>`, `<future>`,
  `<random>`, `<atomic>`, `<mutex>`, `<condition_variable>`, `<fstream>`, `<cstdio>`, or
  `<ctime>`.
- **Zero wire vocabulary**: never add wire field names (`titleId`, `serverId`, `sessionPath`,
  `xgpuweb`, `transferUri`, `MRU`, `cloudgame_active`) to `packages/core/src/`.
- **Strict determinism**: pass explicit `now_ms` timestamps and `RandomPort` (or pure inputs)
  into policies and state machines; no wall-clock reads, sleeps, or nondeterministic globals.
- **Single source of truth**: capability/auto-bitrate/network/media/input/update policy,
  HUD formatting, layout math, and playability rules live here; adapters consume them without
  duplicating math.
- **FeatureFlags**: experimental flags (`Experimental`) default to `false` (Off) and must be
  explicitly opted into; never ship experimental behavior enabled by default.
- **Opaque IDs & clean errors**: `GameId`/`ProductId` are opaque; return `DomainError` /
  `Result<T>`, never raw HTTP status text or `errno`.
