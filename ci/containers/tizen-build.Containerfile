# Reproducible Samsung Tizen 5.5+ WebAssembly build container.
# Carries Tizen Studio Web CLI 5.6 (WGT signing/packaging) and the Samsung
# Emscripten SDK 1.39.4.7 (fastcomp) toolchain. Repo and fetched third_party are
# mounted at run time; no tokens or app data are baked into the image.
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive

ARG TIZEN_CLI_URL=https://download.tizen.org/sdk/Installer/tizen-studio_5.6/web-cli_Tizen_Studio_5.6_ubuntu-64.bin
ARG TIZEN_CLI_SHA256=89c84fbc474dcfb02af193bcc763e2e7bf3259bf34cbf6b7f44ec2da024db7df
ARG EMSDK_URL=https://developer.samsung.com/smarttv/file/a5013a65-af11-4b59-844f-2d34f14d19a9
ARG EMSDK_SHA256=448c61e0ffdcc013536600eeb2e764abfa4ec49177489a563be27e3d2a5d8f4e

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl wget git unzip zip python3 python2 python2.7 expect \
        nodejs npm pkg-config build-essential cmake ninja-build \
        libxml2 libtinfo5 zlib1g fonts-dejavu-core openssl \
    && ln -sf /usr/bin/python2 /usr/bin/python \
    && rm -rf /var/lib/apt/lists/*

# Tizen Studio refuses to install as root, so install it as a dedicated user and
# expose the CLI/data directories from /opt for any container user.
RUN useradd -m -s /bin/bash -u 1000 builder \
    && curl -fsSL -o /tmp/tizen-web-cli.bin "${TIZEN_CLI_URL}" \
    && echo "${TIZEN_CLI_SHA256}  /tmp/tizen-web-cli.bin" | sha256sum -c - \
    && install -o builder -g builder -m 0755 /tmp/tizen-web-cli.bin /home/builder/tizen-web-cli.bin \
    && su - builder -c 'cd /home/builder && yes | ./tizen-web-cli.bin --accept-license' > /tmp/tizen-install.log 2>&1 \
    && tail -n 5 /tmp/tizen-install.log \
    && rm -f /tmp/tizen-web-cli.bin /tmp/tizen-install.log /home/builder/tizen-web-cli.bin \
    && ln -s /home/builder/tizen-studio /opt/tizen-studio \
    && ln -s /home/builder/tizen-studio-data /opt/tizen-studio-data \
    && mkdir -p /tmp/tizen-cert && cd /tmp/tizen-cert \
    && /opt/tizen-studio/tools/ide/bin/tizen certificate -a OpenXCloud -p openxcloud-dev -f OpenXCloudDev -n OpenXCloud \
        -e dev@openxcloud.invalid -c US -s CA -o OpenXCloud -u Dev \
    && /opt/tizen-studio/tools/ide/bin/tizen security-profiles add -f -n OpenXCloudDev \
        -a /home/builder/tizen-studio-data/keystore/author/OpenXCloudDev.p12 -p openxcloud-dev \
    && python3 -c "import pathlib; p=pathlib.Path('/home/builder/tizen-studio-data/profile/profiles.xml'); s=p.read_text(); s=s.replace('password=\"/home/builder/tizen-studio-data/keystore/author/OpenXCloudDev.pwd\"','password=\"sMzDBD3xEgns5mAWd1rY3w==\"'); s=s.replace('password=\"/home/builder/tizen-studio-data/tools/certificate-generator/certificates/distributor/tizen-distributor-signer.pwd\"','password=\"Vy63flx5JBMc5GA4iEf8oFy+8aKE7FX/+arrDcO4I5k=\"'); p.write_text(s)" \
    && rm -rf /tmp/tizen-cert \
    && chmod -R a+rX /home/builder/tizen-studio \
    && chmod -R a+rwX /home/builder/tizen-studio-data

# Samsung Emscripten SDK 1.39.4.7 (fastcomp, Clang 6) with Tizen WASM player libraries.
RUN curl -fsSL -o /tmp/emsdk.zip "${EMSDK_URL}" \
    && echo "${EMSDK_SHA256}  /tmp/emsdk.zip" | sha256sum -c - \
    && unzip -q /tmp/emsdk.zip -d /opt \
    && mv /opt/emscripten-release-bundle/emsdk /opt/emsdk \
    && rm -rf /tmp/emsdk.zip /opt/emscripten-release-bundle \
    && chmod +x /opt/emsdk/emsdk \
    && cd /opt/emsdk \
    && ./emsdk activate latest-fastcomp \
    && cp "${HOME}/.emscripten" /opt/emsdk/.emscripten \
    && rm -f "${HOME}/.emscripten" \
    && mkdir -p /opt/emsdk/em_cache \
    && chmod -R a+rwX /opt/emsdk

ENV EMSDK=/opt/emsdk
ENV EM_CONFIG=/opt/emsdk/.emscripten
ENV EM_CACHE=/opt/emsdk/em_cache
ENV PATH=/opt/emsdk:/opt/emsdk/fastcomp/emscripten:/opt/emsdk/node/12.9.1_64bit/bin:/opt/tizen-studio/tools/ide/bin:/opt/tizen-studio/tools:$PATH

# Prebuild Emscripten system libs and Tizen ports into the shared cache so app builds
# are offline after image creation.
RUN mkdir -p /tmp/port-warmup && cd /tmp/port-warmup \
    && printf '#include <SDL2/SDL.h>\n#include <curl/curl.h>\n#include <openssl/ssl.h>\nint main(){return 0;}\n' > warmup.cpp \
    && em++ -std=c++17 -O1 -pthread warmup.cpp \
        -s USE_SDL=2 -s USE_CURL=1 -s USE_CRYPTO=1 -s USE_SSL=1 -s USE_PTHREADS=1 \
        -s ENVIRONMENT_MAY_BE_TIZEN=1 -s ALLOW_MEMORY_GROWTH=1 -s WASM_MEM_MAX=1073741824 \
        -o warmup.js \
    && cd / && rm -rf /tmp/port-warmup \
    && chmod a+rx /home/builder \
    && chmod -R a+rwX /opt/emsdk/em_cache \
    && rm -f /opt/emsdk/em_cache.lock

CMD ["sleep", "infinity"]
