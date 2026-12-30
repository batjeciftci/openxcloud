# OpenXCloud Google Cast Custom Web Receiver

Static, zero-dependency ES2018 Custom Web Receiver for Google Cast devices (Chromecast, Google TV, Nest Hub, and Cast-capable smart TVs).

The receiver opens a direct WebRTC connection to the game stream while the phone keeps all authentication and HTTP session management local. Zero Microsoft or Xbox tokens ever leave the phone or cross the Cast channel.

## Architecture Overview

- **Zero build step**: `index.html` and `receiver.js` deploy directly as static files (for example via GitHub Pages).
- **Direct WebRTC video/audio**: Fullscreen muted `<video id="stream" autoplay playsinline muted>` paired with a decoupled `<audio id="audioStream" autoplay>` element, H.264 preference, and zero-buffer low-latency receiver hints (`jitterBufferTarget = 0`, `playoutDelayHint = 0`).
- **Dual-route input**:
  - Primary (Route B): 1-3 ms local LAN P2P WebRTC DataChannel (`oxc-input`) carrying 20-byte little-endian binary gamepad packets.
  - Fallback (Route A): compact JSON over `urn:x-cast:io.github.batjeciftci.openxcloud` when Wi-Fi AP client isolation blocks direct LAN UDP.
  - Shared monotonic sequence deduplication and 500 ms deadman neutralization on disconnect.

## Default Published Receiver (`771890A5`)

OpenXCloud bakes the published Google Cast Custom Receiver App ID `771890A5` as the compile-time default (`XC_GOOGLE_CAST_APP_ID="771890A5"`), served from `https://batjeciftci.github.io/openxcloud/cast-receiver/`. Standard builds work out of the box with no manual App ID setup.

Follow the steps below only if you want to self-host your own fork of `platforms/cast-receiver/` with a custom Google Cast App ID.

## Step 1: Publish `platforms/cast-receiver/` on GitHub Pages

Google Cast requires your Custom Web Receiver URL to be served over HTTPS.

1. In your GitHub repository settings, open **Settings -> Pages**.
2. Under **Build and deployment**, select **GitHub Actions** as the source so `.github/workflows/pages.yml` stages `platforms/cast-receiver/` into `/cast-receiver/` automatically on pushes to `main`.
3. Verify the HTTPS URL serves `index.html` and `receiver.js`, for example:
   ```text
   https://<your-github-username>.github.io/openxcloud/cast-receiver/
   ```

## Step 2: Register a Custom Web Receiver App ID ($5 one-time Google fee)

1. Open the [Google Cast SDK Developer Console](https://cast.google.com/publish/) and sign in with a Google account ($5 one-time registration fee).
2. Click **Add New Application** -> select **Custom Receiver**.
3. Fill in:
   - **Name**: `OpenXCloud`
   - **Receiver Application URL**: `https://<your-github-username>.github.io/openxcloud/cast-receiver/`
   - **Supports Casting to Audio-Only Devices**: leave **unchecked** (video-out receivers only).
4. Save the application and copy the 8-character uppercase hex **Application ID** (format: `^[0-9A-F]{8}$`, e.g. `A1B2C3D4`).
5. For unpublished testing, add your Cast device's serial number under **Cast Receiver Devices** in the console and reboot the Cast device so it picks up the test registration.

## Step 3: Override the App ID in OpenXCloud (optional)

You can override the default `771890A5` App ID at runtime in `conf/settings.json` without rebuilding the APK, or set a different compile-time default at build time:

### Option A: Runtime override (`settings.json`)

Add `"cast_app_id"` to `conf/settings.json` (8 uppercase hex characters):

```json
{
  "cast_app_id": "A1B2C3D4"
}
```

Invalid values are ignored on load and omitted on save. When neither a runtime override nor a compile-time default is configured, the Android Google Cast Picker still discovers nearby Cast displays and displays an inline configuration banner when you select a device.

### Option B: Compile-time override

Pass `XC_GOOGLE_CAST_APP_ID` when configuring CMake or building Android:

```sh
XC_GOOGLE_CAST_APP_ID=A1B2C3D4 release/scripts/build-android.sh "$(cat VERSION)"
```

Precedence: validated runtime `cast_app_id` in `settings.json` overrides the compile-time `XC_GOOGLE_CAST_APP_ID` (default `771890A5`).
