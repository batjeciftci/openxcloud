# Reproducible Android & Android TV (minSdk 21, targetSdk 36) build container.
# Builds on ghcr.io/cirruslabs/android-sdk:36 (Ubuntu 24.04, JDK 21, build-tools 36.0.0,
# android-36 platform) and adds Android NDK r27c, native cross-build tooling, DejaVu Sans,
# Mozilla CA certificates and a local dev signing keystore.
# Repo and fetched third_party are mounted at run time; no tokens or app data are baked in.
FROM ghcr.io/cirruslabs/android-sdk:36

ENV DEBIAN_FRONTEND=noninteractive

ARG ANDROID_NDK_VERSION=27.2.12479018

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl git unzip zip \
        build-essential cmake ninja-build pkg-config \
        python3 perl make autoconf automake libtool \
        fonts-dejavu-core librsvg2-bin \
    && rm -rf /var/lib/apt/lists/*

# Install pinned Android NDK r27c (supports minSdk 21 and 16 KB page alignment).
RUN yes | sdkmanager --licenses >/dev/null 2>&1 || true \
    && sdkmanager --install "ndk;${ANDROID_NDK_VERSION}" \
    && chmod -R a+rX "${ANDROID_HOME}"

# Generate a deterministic local dev signing keystore (override via XC_ANDROID_KEYSTORE*
# env vars for real release signing).
RUN mkdir -p /opt/openxcloud-keys \
    && keytool -genkeypair -noprompt \
        -keystore /opt/openxcloud-keys/dev.keystore \
        -storetype PKCS12 \
        -storepass openxcloud-dev \
        -keypass openxcloud-dev \
        -alias openxcloud-dev \
        -keyalg RSA -keysize 2048 \
        -validity 10000 \
        -dname "CN=OpenXCloud Dev, OU=Dev, O=OpenXCloud, L=Local, ST=Local, C=US" \
    && chmod -R a+rX /opt/openxcloud-keys

ENV ANDROID_NDK_VERSION=${ANDROID_NDK_VERSION}
ENV ANDROID_NDK_HOME=${ANDROID_HOME}/ndk/${ANDROID_NDK_VERSION}
ENV ANDROID_NDK_ROOT=${ANDROID_HOME}/ndk/${ANDROID_NDK_VERSION}
ENV ANDROID_BUILD_TOOLS=${ANDROID_HOME}/build-tools/36.0.0
ENV ANDROID_PLATFORM_JAR=${ANDROID_HOME}/platforms/android-36/android.jar
ENV XC_ANDROID_DEV_KEYSTORE=/opt/openxcloud-keys/dev.keystore
ENV PATH=${ANDROID_BUILD_TOOLS}:${ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin:${PATH}

CMD ["sleep", "infinity"]
