# platforms/android/AGENTS.md

Android & Android TV (`minSdk 21` / Android 5.0 through `targetSdk 36` / Android 16) universal
3-ABI (`armeabi-v7a`, `arm64-v8a`, `x86_64`) platform group (`xc_platform_android`, `libmain.so`).

## Invariants

- **Zero AndroidX or Google Play Services**: pure NDK + thin `OpenXCloudActivity.java` +
  SDL2. Keep `android:extractNativeLibs="false"`, `ZIP_STORED` `.so`, `zipalign -P 16 4`,
  and v1+v2+v3 APK signing (v1 required for Android 5/6).
- **API 24+/27+ `dlsym` without `dlclose`**: resolve `AMediaCodec_setOutputSurface`,
  `getifaddrs`/`freeifaddrs` (API 24+), and `libaaudio.so` (API 27+) via `dlsym` at runtime
  with clean API 21-23 fallbacks. **Never call `dlclose()`** on Android system libraries
  (enforced by `ci/scripts/check-hygiene.sh`).
- **Fail-closed symbol audit**: `e2e/android/test_android_packaging.py` and
  `release/scripts/build-android.sh` verify `llvm-nm -D -u` has zero direct undefined
  API 24+/27+ symbols (no `-laaudio`, no direct `AMediaCodec_setOutputSurface`).
- **Foreground-only `WifiLock` & `MulticastLock`**: hold `WifiLock` only during active
  streaming/Cast in foreground; hold `MulticastLock` only during foreground Companion/Cast
  discovery scans (never during streaming). Release both in `onPause()` and `onDestroy()`.
- **Hole-punching & audio**: boot single-surface (`mVideoSurface` `GONE` until stream starts);
  AAudio `dataCallback`/`errorCallback` must be strictly lock-free and allocation-free.
- **Android Automotive OS (AAOS) parked-app safety**: declare optional `android.hardware.type.automotive`,
  `appCategory="game"`, `com.android.automotive` -> `@xml/automotive_app_desc` (`<automotiveApp />`),
  and `distractionOptimized="false"` (never `true`). Detect AAOS with the literal feature string
  `"android.hardware.type.automotive"` (`minSdk 21`-safe), classify as `FormFactor::Tablet` with
  Cast/Companion sender and external `Presentation` disabled, never call `setRequestedOrientation`
  on AAOS, and stop active streams on `SDL_APP_WILLENTERBACKGROUND` / `onPause`.
