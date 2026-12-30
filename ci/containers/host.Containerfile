# Host test and preview-build container. Repo, toolchain and fetched third_party are mounted at
# run time, so this image only carries the toolchain-independent host tools.
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential clang cmake ninja-build python3 pkg-config \
        libsdl2-dev fonts-dejavu-core \
        libssl-dev libcurl4-openssl-dev libopus-dev zlib1g-dev \
        ca-certificates curl git \
    && rm -rf /var/lib/apt/lists/*
CMD ["sleep", "infinity"]
