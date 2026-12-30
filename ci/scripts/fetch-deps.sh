#!/bin/bash
# Fetch third-party dependencies into third_party/ (git-ignored) at the versions in use.
# Also needs the webOS toolchain (openlgtv/buildroot-nc4, arm-webos-linux-gnueabi x86_64) unpacked at
# ~/toolchains/arm-webos-linux-gnueabi_sdk-buildroot with relocate-sdk.sh run once.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p third_party && cd third_party

# WebRTC (data channels + media transport)
if [[ ! -d libdatachannel ]]; then
    git clone -q --depth 1 --branch v0.25.0 --recurse-submodules --shallow-submodules \
        https://github.com/paullouisageneau/libdatachannel.git
fi

# Simple Sink For Streaming: hardware A/V output through webOS NDL (used by Moonlight for webOS)
if [[ ! -d ss4s ]]; then
    git clone -q --recurse-submodules https://github.com/mariotaku/ss4s.git
    git -C ss4s checkout -q dfba721
    git -C ss4s submodule update -q --init --recursive
fi

# Opus decoder (the TV's NDL audio on webOS 4 takes PCM, not Opus)
if [[ ! -d opus ]]; then
    git clone -q --depth 1 --branch v1.5.2 https://github.com/xiph/opus.git
fi

# On-screen UI: stb_truetype (text with the TV's own fonts) and Nayuki's QR code generator
if [[ ! -d stb ]]; then
    git clone -q https://github.com/nothings/stb.git
    git -C stb checkout -q 21866938dc8288aec83f31bb02e655a0d3847cd7
fi
if [[ ! -d qrcodegen ]]; then
    git clone -q --depth 1 --branch v1.8.0 https://github.com/nayuki/QR-Code-generator.git qrcodegen
fi

# SDL2 with the webOS Wayland driver (the SDK's SDL2 has only the dummy video driver)
if [[ ! -d sdl2-webos ]]; then
    mkdir sdl2-webos
    curl -sSLf https://github.com/webosbrew/SDL-webOS/releases/download/release-2.30.12-webos.5/SDL2-2.30.12-webos.tar.gz \
        | tar xz -C sdl2-webos
fi

# Android cross-build dependencies (OpenSSL 3.5.10 LTS, curl 8.12.1, SDL2 2.30.12)
if [[ ${XC_FETCH_ANDROID:-0} == 1 || ${1:-} == android || ${1:-} == all ]]; then
    if [[ ! -d openssl ]]; then
        mkdir openssl
        curl -sSLf https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz \
            | tar xz --strip-components=1 -C openssl
    fi
    if [[ ! -d curl ]]; then
        mkdir curl
        curl -sSLf https://github.com/curl/curl/releases/download/curl-8_12_1/curl-8.12.1.tar.gz \
            | tar xz --strip-components=1 -C curl
    fi
    if [[ ! -d sdl2 ]]; then
        mkdir sdl2
        curl -sSLf https://github.com/libsdl-org/SDL/releases/download/release-2.30.12/SDL2-2.30.12.tar.gz \
            | tar xz --strip-components=1 -C sdl2
    fi
fi

echo "Dependencies ready in $(pwd)"
