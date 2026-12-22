# Corrected cross toolchain for webOS 3.5+ (ARMv7 EABI5 soft-float, glibc 2.12.2 sysroot)
# Host-agnostic: point WEBOS_TOOLCHAIN at a webOS native-toolchain buildroot.
# Uses the real compiler (bin/arm-webos-linux-gnueabi-gcc.br_real) to avoid the wrapper
# sysroot mismatch on some hosts (e.g. macOS arm64).
#
# Usage:
#   cmake -DCMAKE_TOOLCHAIN_FILE=native-app/cmake/webos-toolchain.cmake ...

if(DEFINED ENV{WEBOS_TOOLCHAIN} AND NOT "$ENV{WEBOS_TOOLCHAIN}" STREQUAL "")
    set(_webos_toolchain_default "$ENV{WEBOS_TOOLCHAIN}")
else()
    set(_webos_toolchain_default "$ENV{HOME}/toolchains/arm-webos-linux-gnueabi_sdk-buildroot")
endif()
set(WEBOS_TOOLCHAIN "${_webos_toolchain_default}" CACHE PATH "webOS buildroot toolchain root")
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR armv7l)

set(CMAKE_SYSROOT "${WEBOS_TOOLCHAIN}/arm-webos-linux-gnueabi/sysroot")

# Use the real compilers, not the shell wrappers (wrappers inject a wrong --sysroot on macOS arm64).
set(CMAKE_C_COMPILER "${WEBOS_TOOLCHAIN}/bin/arm-webos-linux-gnueabi-gcc.br_real")
set(CMAKE_CXX_COMPILER "${WEBOS_TOOLCHAIN}/bin/arm-webos-linux-gnueabi-g++.br_real")
set(CMAKE_AR "${WEBOS_TOOLCHAIN}/bin/arm-webos-linux-gnueabi-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${WEBOS_TOOLCHAIN}/bin/arm-webos-linux-gnueabi-ranlib" CACHE FILEPATH "")
set(CMAKE_STRIP "${WEBOS_TOOLCHAIN}/bin/arm-webos-linux-gnueabi-strip" CACHE FILEPATH "")
set(CMAKE_OBJCOPY "${WEBOS_TOOLCHAIN}/bin/arm-webos-linux-gnueabi-objcopy" CACHE FILEPATH "")
set(CMAKE_OBJDUMP "${WEBOS_TOOLCHAIN}/bin/arm-webos-linux-gnueabi-objdump" CACHE FILEPATH "")

# Compile flags: ensure explicit sysroot is passed to compiler invocations too (belt and braces).
set(CMAKE_C_FLAGS_INIT "--sysroot=${CMAKE_SYSROOT} -D_LARGEFILE_SOURCE -D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64")
set(CMAKE_CXX_FLAGS_INIT "--sysroot=${CMAKE_SYSROOT} -D_LARGEFILE_SOURCE -D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64")

# Match Buildroot build-type flags. IMPORTANT: do NOT use CMake's default -O3 for Release:
# GCC 12.2.0 cross-compiler hangs (>27 min in GMP/MPFR) compiling libdatachannel src/plihandler.cpp at -O3;
# -O2 finishes in ~0.6 s.
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O2 -g -DNDEBUG" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "-O2 -g -DNDEBUG" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_MINSIZEREL "-Os -DNDEBUG" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_MINSIZEREL "-Os -DNDEBUG" CACHE STRING "" FORCE)

# Search host tools on host, target headers/libs/packages in the sysroot.
set(CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Buildroot pkg-config wrapper (cross pkgconf) lives in the toolchain bin. Do not mutate
# PKG_CONFIG_* ENV here: CMake re-evaluates the toolchain file in try_compile contexts
# without -D overrides, and ENV changes would reset the paths to the HOME fallback.
set(CMAKE_PROGRAM_PATH "${WEBOS_TOOLCHAIN}/bin")
