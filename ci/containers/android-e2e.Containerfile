# Headless KVM-accelerated Android TV x86_64 E2E container.
# Builds on the cached Android SDK 36 image with a pre-configured 1920x1080 Android TV AVD.
# Repo, APKs and optional local seed files are mounted at run time; zero tokens are baked in.
FROM ghcr.io/cirruslabs/android-sdk:36

ARG ANDROID_TV_SYSTEM_IMAGE="system-images;android-36;android-tv;x86_64"
ARG ANDROID_TV_AVD="openxcloud_tv"
ARG ANDROID_BUILD_TOOLS_DIR="/opt/android-sdk-linux/build-tools/36.0.0"

ENV ANDROID_AVD_HOME="/root/.android/avd" \
    ANDROID_TV_AVD="${ANDROID_TV_AVD}" \
    ANDROID_TV_SYSTEM_IMAGE="${ANDROID_TV_SYSTEM_IMAGE}" \
    PATH="${PATH}:${ANDROID_BUILD_TOOLS_DIR}"

RUN set -eux; \
    yes | sdkmanager --licenses >/dev/null 2>&1 || true; \
    sdkmanager --install "${ANDROID_TV_SYSTEM_IMAGE}"; \
    rm -rf "${ANDROID_HOME}/.temp"; \
    mkdir -p "${ANDROID_AVD_HOME}"; \
    echo no | avdmanager create avd \
        --force \
        --name "${ANDROID_TV_AVD}" \
        --package "${ANDROID_TV_SYSTEM_IMAGE}" \
        --device "tv_1080p"; \
    python3 - "${ANDROID_AVD_HOME}/${ANDROID_TV_AVD}.avd/config.ini" <<'PY'
import sys
from pathlib import Path

cfg_path = Path(sys.argv[1])
overrides = {
    "disk.dataPartition.size": "2048M",
    "hw.audioInput": "no",
    "hw.audioOutput": "no",
    "hw.dPad": "yes",
    "hw.gpu.enabled": "yes",
    "hw.gpu.mode": "swiftshader_indirect",
    "hw.keyboard": "yes",
    "hw.lcd.density": "320",
    "hw.lcd.height": "1080",
    "hw.lcd.width": "1920",
    "hw.ramSize": "2048",
}
lines = []
seen = set()
if cfg_path.is_file():
    for raw in cfg_path.read_text(encoding="utf-8").splitlines():
        if "=" in raw:
            key = raw.split("=", 1)[0].strip()
            if key in overrides:
                lines.append(f"{key}={overrides[key]}")
                seen.add(key)
                continue
        lines.append(raw)
for key, value in overrides.items():
    if key not in seen:
        lines.append(f"{key}={value}")
cfg_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
PY
RUN command -v python3 && command -v adb && command -v aapt2 && command -v emulator

RUN cat <<'EOF' > /usr/local/bin/xc-android-boot
#!/bin/bash
# Start the pre-configured headless Android TV AVD and wait for sys.boot_completed=1.
set -euo pipefail

avd="${ANDROID_TV_AVD:-openxcloud_tv}"
gpu="${ANDROID_TV_GPU:-swiftshader_indirect}"
memory="${ANDROID_TV_MEMORY:-2048}"
port="${ANDROID_TV_PORT:-5554}"
timeout_s="${ANDROID_TV_BOOT_TIMEOUT:-180}"
log_file="${ANDROID_TV_LOG:-/tmp/xc-android-emulator.log}"
serial="emulator-${port}"

accel="auto"
if [[ -r /dev/kvm && -w /dev/kvm ]]; then
    accel="on"
fi

adb start-server >/dev/null 2>&1 || true
emulator \
    -avd "${avd}" \
    -port "${port}" \
    -no-window \
    -no-audio \
    -no-boot-anim \
    -no-snapshot-save \
    -gpu "${gpu}" \
    -memory "${memory}" \
    -accel "${accel}" \
    >"${log_file}" 2>&1 &
emu_pid=$!

deadline=$((SECONDS + timeout_s))
while (( SECONDS < deadline )); do
    if ! kill -0 "${emu_pid}" 2>/dev/null; then
        echo "xc-android-boot: emulator exited early (pid ${emu_pid})" >&2
        tail -n 40 "${log_file}" >&2 || true
        exit 1
    fi
    booted=$(adb -s "${serial}" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r\n' || true)
    if [[ "${booted}" == "1" ]]; then
        echo "${serial} (pid=${emu_pid})"
        exit 0
    fi
    sleep 2
done

echo "xc-android-boot: timed out waiting for ${serial} after ${timeout_s}s" >&2
kill "${emu_pid}" 2>/dev/null || true
tail -n 40 "${log_file}" >&2 || true
exit 1
EOF
RUN chmod +x /usr/local/bin/xc-android-boot

CMD ["sleep", "infinity"]
