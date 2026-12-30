# Headless Samsung Tizen WASM E2E container (Chromium + SwiftShader WebGL, no KVM required).
# Runs identically in local Podman and GitHub Actions CI. Repo and signed .wgt artifacts are
# mounted at run time; no tokens, app data or .wgt files are baked into the image.
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
        chromium \
        python3 \
        ca-certificates \
        fonts-dejavu-core \
        unzip \
    && rm -rf /var/lib/apt/lists/*
CMD ["sleep", "infinity"]
