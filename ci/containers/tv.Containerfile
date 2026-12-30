# Headless Beanjar workbench for real LG TV firmware. Firmware is mounted read-only at run time;
# no firmware, tokens or VM state is baked into the image.
FROM debian:trixie-slim

ARG BEANJAR_VERSION=0.9.0
ARG EPK2EXTRACT_COMMIT=8631d610cb0f8f5205fd21d01f27f268451953c6
ARG ARES_CLI_VERSION=0.7.3
ARG ARES_CLI_SHA256=4cc59a6d4a3a1835eaea7d7f789b0de3be3eb7e7f8feb01436bc6a434120c9ae

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl git build-essential cmake \
        liblzo2-dev libssl-dev zlib1g-dev \
        libegl-mesa0 libgl1-mesa-dri \
    && rm -rf /var/lib/apt/lists/*

RUN set -eux; \
    base="https://github.com/webosbrew/beanjar/releases/download/v${BEANJAR_VERSION}"; \
    cd /tmp; \
    for pkg in beanjar beanjar-qemu beanjar-vnc; do \
        curl -fsSLO "$base/${pkg}_${BEANJAR_VERSION}_amd64.deb"; \
    done; \
    curl -fsSLO "$base/beanjar-guest_${BEANJAR_VERSION}_all.deb"; \
    curl -fsSLO "$base/SHA256SUMS"; \
    sha256sum -c SHA256SUMS --ignore-missing; \
    apt-get update; \
    apt-get install -y --no-install-recommends ./beanjar*.deb; \
    rm -rf /var/lib/apt/lists/* /tmp/beanjar*.deb /tmp/SHA256SUMS

RUN git clone -q https://github.com/openlgtv/epk2extract.git /tmp/epk2extract && \
    cd /tmp/epk2extract && git checkout -q "$EPK2EXTRACT_COMMIT" && \
    CMAKE_FLAGS=-DCMAKE_BUILD_TYPE=Test ./build.sh && \
    mkdir -p /opt/epk2extract && \
    cp build_linux/epk2extract build_linux/*.pem build_linux/*.key /opt/epk2extract/ && \
    ln -s /opt/epk2extract/epk2extract /usr/local/bin/epk2extract && \
    rm -rf /tmp/epk2extract

RUN set -eux; \
    url="https://github.com/webosbrew/ares-cli-rs/releases/download/v${ARES_CLI_VERSION}/ares-cli-rs-v${ARES_CLI_VERSION}-linux-x86_64.tar.gz"; \
    cd /tmp; \
    curl -fsSLO "$url"; \
    echo "${ARES_CLI_SHA256}  ares-cli-rs-v${ARES_CLI_VERSION}-linux-x86_64.tar.gz" | sha256sum -c -; \
    tar xzf "ares-cli-rs-v${ARES_CLI_VERSION}-linux-x86_64.tar.gz"; \
    install -m 0755 "ares-cli-rs-v${ARES_CLI_VERSION}-linux-x86_64"/ares-* /usr/local/bin/; \
    rm -rf /tmp/ares-cli-rs-*

CMD ["sleep", "infinity"]
