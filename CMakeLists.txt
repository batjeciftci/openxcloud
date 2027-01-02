cmake_minimum_required(VERSION 3.16)
project(openxcloud C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(XC_APP_VERSION "" CACHE STRING "Displayed app version")
if (NOT XC_APP_VERSION AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" XC_APP_VERSION LIMIT_COUNT 1)
endif ()
if (NOT XC_APP_VERSION)
    set(XC_APP_VERSION "dev")
endif ()

option(XC_PREVIEW_BUILD "Preview build with placeholder identity and PII-free screenshot surfaces" OFF)
set(XC_PREVIEW_LABEL "" CACHE STRING "Preview build label shown in the preview watermark")
set(XC_GOOGLE_CAST_APP_ID "771890A5" CACHE STRING "Compile-time default Google Cast Custom Receiver App ID (8 uppercase hex chars)")
option(XC_USE_CCACHE "Use ccache as C/C++ compiler launcher when available" ON)
option(XC_WERROR "Treat compiler warnings as errors on OpenXCloud targets" OFF)

set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# Target platform: cross builds default to webOS (or android/tizen from toolchain); native builds are host tools/test client.
set(XC_TARGET_PLATFORM "" CACHE STRING "Target platform: host, desktop, webos, tizen or android (empty = auto)")
if (NOT XC_TARGET_PLATFORM)
    if (EMSCRIPTEN)
        set(XC_TARGET_PLATFORM tizen)
    elseif (ANDROID)
        set(XC_TARGET_PLATFORM android)
    elseif (CMAKE_CROSSCOMPILING)
        set(XC_TARGET_PLATFORM webos)
    else ()
        set(XC_TARGET_PLATFORM host)
    endif ()
endif ()
string(TOLOWER "${XC_TARGET_PLATFORM}" XC_TARGET_PLATFORM)
set(XC_TARGET_WEBOS OFF)
set(XC_TARGET_TIZEN OFF)
set(XC_TARGET_ANDROID OFF)
set(XC_TARGET_DESKTOP OFF)
if (XC_TARGET_PLATFORM STREQUAL "webos")
    set(XC_TARGET_WEBOS ON)
elseif (XC_TARGET_PLATFORM STREQUAL "tizen")
    set(XC_TARGET_TIZEN ON)
elseif (XC_TARGET_PLATFORM STREQUAL "android")
    set(XC_TARGET_ANDROID ON)
elseif (XC_TARGET_PLATFORM STREQUAL "desktop")
    set(XC_TARGET_DESKTOP ON)
elseif (NOT XC_TARGET_PLATFORM STREQUAL "host")
    message(FATAL_ERROR "Unsupported XC_TARGET_PLATFORM='${XC_TARGET_PLATFORM}' (expected host, desktop, webos, tizen or android)")
endif ()

if (XC_USE_CCACHE AND NOT XC_TARGET_TIZEN AND NOT CMAKE_C_COMPILER_LAUNCHER AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(XC_CCACHE_PROGRAM ccache)
    if (XC_CCACHE_PROGRAM)
        set(CMAKE_C_COMPILER_LAUNCHER "${XC_CCACHE_PROGRAM}")
        set(CMAKE_CXX_COMPILER_LAUNCHER "${XC_CCACHE_PROGRAM}")
    endif ()
endif ()

set(XC_BUILD_HOST_TESTS_DEFAULT OFF)
if (XC_TARGET_PLATFORM STREQUAL "host")
    set(XC_BUILD_HOST_TESTS_DEFAULT ON)
endif ()
option(XC_BUILD_HOST_TESTS "Build and register CTest host unit test suites" ${XC_BUILD_HOST_TESTS_DEFAULT})

if (MSVC)
    set(XC_WARN_FLAGS /W4)
    if (XC_WERROR)
        list(APPEND XC_WARN_FLAGS /WX)
    endif ()
else ()
    set(XC_WARN_FLAGS -Wall -Wextra -ffunction-sections -fdata-sections)
    if (XC_WERROR)
        list(APPEND XC_WARN_FLAGS -Werror)
    endif ()
endif ()
if (WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
    if (MSVC)
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    endif ()
endif ()

if (XC_TARGET_WEBOS)
    set(LDC_PREFIX ${TP}/install-webos)
elseif (XC_TARGET_TIZEN)
    set(LDC_PREFIX ${TP}/install-tizen)
elseif (XC_TARGET_ANDROID)
    set(LDC_PREFIX ${TP}/install-android/${ANDROID_ABI})
else ()
    set(LDC_PREFIX ${TP}/install-host)
endif ()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

set(XC_HAVE_LIBDATACHANNEL ON)
set(XC_HAVE_OPUS ON)
set(XC_HAVE_CURL ON)

if (XC_TARGET_TIZEN)
    # Emscripten ports supply SDL2, OpenSSL and curl. Tizen sockets run on pthread Workers via
    # SOCKFS/SocketsManager (+ HostResolverSync); SOCKET_HOST_BINDINGS is disabled because its
    # main-thread host imports share libc socket pointers across instances. Four pooled Workers
    # cover permanent startup threads while keeping entry-level Tizen 5.5 (1.5 GB RAM) bounded.
    # 64 MiB initial memory with 256 MiB growth cap bounds startup SAB reservation.
    # libdatachannel and Opus are built for wasm by ci/scripts/build-deps.sh tizen.
    set(XC_TIZEN_EMCC_FLAGS "-D_GNU_SOURCE -pthread -s USE_SDL=2 -s USE_CURL=1 -s USE_CRYPTO=1 -s USE_SSL=1 -s USE_PTHREADS=1 -s PTHREAD_POOL_SIZE=4 -s DEFAULT_PTHREAD_STACK_SIZE=524288 -s DISABLE_EXCEPTION_CATCHING=0 -s ENVIRONMENT_MAY_BE_TIZEN=1 -s SOCKET_HOST_BINDINGS=0 -s ALLOW_MEMORY_GROWTH=1 -s WASM_MEM_MAX=268435456 -s TOTAL_MEMORY=67108864 -s FORCE_FILESYSTEM=1")
    string(APPEND CMAKE_C_FLAGS " ${XC_TIZEN_EMCC_FLAGS}")
    string(APPEND CMAKE_CXX_FLAGS " ${XC_TIZEN_EMCC_FLAGS}")
    string(APPEND CMAKE_EXE_LINKER_FLAGS " -lidbfs.js")
    add_library(CURL::libcurl INTERFACE IMPORTED)
    add_library(OpenSSL::Crypto INTERFACE IMPORTED)
    add_library(OpenSSL::SSL INTERFACE IMPORTED)
    add_library(LibDataChannel::LibDataChannel STATIC IMPORTED)
    set_target_properties(LibDataChannel::LibDataChannel PROPERTIES
        IMPORTED_LOCATION "${TP}/install-tizen/lib/libdatachannel.a"
        INTERFACE_INCLUDE_DIRECTORIES "${TP}/install-tizen/include;${TP}/libdatachannel/deps/json/include"
        INTERFACE_LINK_LIBRARIES "${TP}/install-tizen/lib/libjuice.a;${TP}/install-tizen/lib/libsrtp2.a;${TP}/install-tizen/lib/libusrsctp.a")
    add_library(Opus::opus STATIC IMPORTED)
    set_target_properties(Opus::opus PROPERTIES
        IMPORTED_LOCATION "${TP}/install-tizen/lib/libopus.a"
        INTERFACE_INCLUDE_DIRECTORIES "${TP}/install-tizen/include")
    set(XC_OPUS Opus::opus)
    add_library(SDL2 INTERFACE IMPORTED)
elseif (XC_TARGET_ANDROID)
    # Android NDK cross-build: OpenSSL, curl, libdatachannel, Opus and SDL2 built into install-android/<abi>.
    add_library(OpenSSL::Crypto STATIC IMPORTED)
    set_target_properties(OpenSSL::Crypto PROPERTIES
        IMPORTED_LOCATION "${LDC_PREFIX}/lib/libcrypto.a"
        INTERFACE_INCLUDE_DIRECTORIES "${LDC_PREFIX}/include")
    add_library(OpenSSL::SSL STATIC IMPORTED)
    set_target_properties(OpenSSL::SSL PROPERTIES
        IMPORTED_LOCATION "${LDC_PREFIX}/lib/libssl.a"
        INTERFACE_INCLUDE_DIRECTORIES "${LDC_PREFIX}/include"
        INTERFACE_LINK_LIBRARIES "OpenSSL::Crypto")
    add_library(CURL::libcurl STATIC IMPORTED)
    set_target_properties(CURL::libcurl PROPERTIES
        IMPORTED_LOCATION "${LDC_PREFIX}/lib/libcurl.a"
        INTERFACE_INCLUDE_DIRECTORIES "${LDC_PREFIX}/include"
        INTERFACE_LINK_LIBRARIES "OpenSSL::SSL;OpenSSL::Crypto;z")
    add_library(LibDataChannel::LibDataChannel STATIC IMPORTED)
    set_target_properties(LibDataChannel::LibDataChannel PROPERTIES
        IMPORTED_LOCATION "${LDC_PREFIX}/lib/libdatachannel.a"
        INTERFACE_INCLUDE_DIRECTORIES "${LDC_PREFIX}/include;${TP}/libdatachannel/deps/json/include"
        INTERFACE_LINK_LIBRARIES "${LDC_PREFIX}/lib/libjuice.a;${LDC_PREFIX}/lib/libsrtp2.a;${LDC_PREFIX}/lib/libusrsctp.a;OpenSSL::SSL;OpenSSL::Crypto;dl")
    add_library(Opus::opus STATIC IMPORTED)
    set_target_properties(Opus::opus PROPERTIES
        IMPORTED_LOCATION "${LDC_PREFIX}/lib/libopus.a"
        INTERFACE_INCLUDE_DIRECTORIES "${LDC_PREFIX}/include")
    set(XC_OPUS Opus::opus)
    add_library(SDL2 SHARED IMPORTED)
    set_target_properties(SDL2 PROPERTIES
        IMPORTED_LOCATION "${LDC_PREFIX}/lib/libSDL2.so"
        INTERFACE_INCLUDE_DIRECTORIES "${LDC_PREFIX}/include;${LDC_PREFIX}/include/SDL2")
elseif (XC_TARGET_WEBOS)
    list(APPEND CMAKE_PREFIX_PATH ${LDC_PREFIX})
    find_package(OpenSSL REQUIRED)
    set(LibDataChannel_DIR ${LDC_PREFIX}/lib/cmake/LibDataChannel)
    find_package(LibDataChannel REQUIRED)
    find_package(CURL REQUIRED)
    find_package(PkgConfig REQUIRED)
    set(Opus_DIR ${LDC_PREFIX}/lib/cmake/Opus)
    find_package(Opus REQUIRED)
    set(XC_OPUS Opus::opus)
    set(SDL2_WEBOS_DIR ${TP}/sdl2-webos)
    add_library(SDL2 SHARED IMPORTED)
    set_target_properties(SDL2 PROPERTIES
        IMPORTED_LOCATION ${SDL2_WEBOS_DIR}/lib/libSDL2-2.0.so.0
        INTERFACE_INCLUDE_DIRECTORIES ${SDL2_WEBOS_DIR}/include)
elseif (XC_TARGET_DESKTOP)
    # Native Cross-OS Desktop (Linux, macOS, Windows): OpenSSL, CURL, Opus, SDL2, FFmpeg + libdatachannel.
    list(APPEND CMAKE_PREFIX_PATH ${LDC_PREFIX})
    find_package(OpenSSL REQUIRED)
    find_package(CURL REQUIRED)

    # LibDataChannel discovery: prefer installed CMake config (vcpkg / MSYS2 / install-host),
    # falling back to static archive in third_party/install-host.
    if (EXISTS "${TP}/install-host/lib/cmake/LibDataChannel")
        set(LibDataChannel_DIR "${TP}/install-host/lib/cmake/LibDataChannel")
    endif ()
    find_package(LibDataChannel CONFIG QUIET)
    if (NOT TARGET LibDataChannel::LibDataChannel)
        if (EXISTS "${TP}/install-host/lib/libdatachannel.a")
            set(_xc_ldc_lib "${TP}/install-host/lib/libdatachannel.a")
            set(_xc_ldc_deps
                "${TP}/install-host/lib/libjuice.a"
                "${TP}/install-host/lib/libsrtp2.a"
                "${TP}/install-host/lib/libusrsctp.a"
                OpenSSL::SSL OpenSSL::Crypto)
            if (WIN32)
                list(APPEND _xc_ldc_deps ws2_32 bcrypt crypt32 iphlpapi)
            else ()
                list(APPEND _xc_ldc_deps z ${CMAKE_DL_LIBS})
            endif ()
            add_library(LibDataChannel::LibDataChannel STATIC IMPORTED)
            set_target_properties(LibDataChannel::LibDataChannel PROPERTIES
                IMPORTED_LOCATION "${_xc_ldc_lib}"
                INTERFACE_INCLUDE_DIRECTORIES "${TP}/install-host/include"
                INTERFACE_LINK_LIBRARIES "${_xc_ldc_deps}")
        else ()
            find_package(LibDataChannel REQUIRED)
        endif ()
    endif ()

    find_package(PkgConfig QUIET)

    # Opus: CMake config (vcpkg/MSYS2) or pkg-config (Linux/Homebrew/MSYS2).
    find_package(Opus CONFIG QUIET)
    if (TARGET Opus::opus)
        set(XC_OPUS Opus::opus)
    else ()
        if (NOT PkgConfig_FOUND)
            find_package(PkgConfig REQUIRED)
        endif ()
        pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
        set(XC_OPUS PkgConfig::OPUS)
    endif ()

    # SDL2: CMake config (vcpkg/MSYS2/Homebrew) or pkg-config (Linux/Homebrew/MSYS2).
    find_package(SDL2 CONFIG QUIET)
    if (TARGET SDL2::SDL2)
        add_library(SDL2 INTERFACE)
        target_link_libraries(SDL2 INTERFACE SDL2::SDL2)
    else ()
        if (NOT PkgConfig_FOUND)
            find_package(PkgConfig REQUIRED)
        endif ()
        pkg_check_modules(SDL2_PKG REQUIRED IMPORTED_TARGET sdl2)
        add_library(SDL2 INTERFACE)
        target_link_libraries(SDL2 INTERFACE PkgConfig::SDL2_PKG)
    endif ()
    if (WIN32)
        target_compile_definitions(SDL2 INTERFACE SDL_MAIN_HANDLED)
    endif ()

    # FFmpeg (libavcodec, libavutil, libswscale): pkg-config first, then find_path/find_library (vcpkg/Windows).
    add_library(xc_ffmpeg INTERFACE)
    set(_xc_ffmpeg_found OFF)
    if (PkgConfig_FOUND)
        pkg_check_modules(FFMPEG_AVCODEC QUIET IMPORTED_TARGET libavcodec)
        pkg_check_modules(FFMPEG_AVUTIL QUIET IMPORTED_TARGET libavutil)
        pkg_check_modules(FFMPEG_SWSCALE QUIET IMPORTED_TARGET libswscale)
        if (TARGET PkgConfig::FFMPEG_AVCODEC AND TARGET PkgConfig::FFMPEG_AVUTIL AND TARGET PkgConfig::FFMPEG_SWSCALE)
            target_link_libraries(xc_ffmpeg INTERFACE
                PkgConfig::FFMPEG_AVCODEC PkgConfig::FFMPEG_AVUTIL PkgConfig::FFMPEG_SWSCALE)
            set(_xc_ffmpeg_found ON)
        endif ()
    endif ()
    if (NOT _xc_ffmpeg_found)
        find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
        find_library(FFMPEG_AVCODEC_LIB NAMES avcodec libavcodec REQUIRED)
        find_library(FFMPEG_AVUTIL_LIB NAMES avutil libavutil REQUIRED)
        find_library(FFMPEG_SWSCALE_LIB NAMES swscale libswscale REQUIRED)
        target_include_directories(xc_ffmpeg SYSTEM INTERFACE ${FFMPEG_INCLUDE_DIR})
        target_link_libraries(xc_ffmpeg INTERFACE
            ${FFMPEG_AVCODEC_LIB} ${FFMPEG_AVUTIL_LIB} ${FFMPEG_SWSCALE_LIB})
    endif ()
else ()
    # Host build (test client and/or CTest host suites).
    list(APPEND CMAKE_PREFIX_PATH ${LDC_PREFIX})
    find_package(OpenSSL REQUIRED)
    if (XC_BUILD_HOST_TESTS)
        find_package(CURL QUIET)
    else ()
        find_package(CURL REQUIRED)
    endif ()
    if (NOT CURL_FOUND)
        set(XC_HAVE_CURL OFF)
    endif ()

    if (EXISTS "${TP}/install-host/lib/libdatachannel.a")
        set(LibDataChannel_DIR ${TP}/install-host/lib/cmake/LibDataChannel)
        find_package(LibDataChannel QUIET)
        if (NOT TARGET LibDataChannel::LibDataChannel)
            add_library(LibDataChannel::LibDataChannel STATIC IMPORTED)
            set_target_properties(LibDataChannel::LibDataChannel PROPERTIES
                IMPORTED_LOCATION "${TP}/install-host/lib/libdatachannel.a"
                INTERFACE_INCLUDE_DIRECTORIES "${TP}/install-host/include"
                INTERFACE_LINK_LIBRARIES "${TP}/install-host/lib/libjuice.a;${TP}/install-host/lib/libsrtp2.a;${TP}/install-host/lib/libusrsctp.a;OpenSSL::SSL;OpenSSL::Crypto;z;${CMAKE_DL_LIBS}")
        endif ()
    elseif (XC_BUILD_HOST_TESTS)
        set(XC_HAVE_LIBDATACHANNEL OFF)
    else ()
        set(LibDataChannel_DIR ${TP}/install-host/lib/cmake/LibDataChannel)
        find_package(LibDataChannel REQUIRED)
    endif ()

    find_package(PkgConfig QUIET)
    if (PkgConfig_FOUND)
        if (XC_BUILD_HOST_TESTS)
            pkg_check_modules(OPUS QUIET IMPORTED_TARGET opus)
        else ()
            pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
        endif ()
    endif ()
    if (TARGET PkgConfig::OPUS)
        set(XC_OPUS PkgConfig::OPUS)
    else ()
        set(XC_HAVE_OPUS OFF)
    endif ()
endif ()

set(XC_HAVE_LIBDATACHANNEL "${XC_HAVE_LIBDATACHANNEL}" CACHE INTERNAL "Whether host/target libdatachannel is available")
set(XC_HAVE_OPUS "${XC_HAVE_OPUS}" CACHE INTERNAL "Whether host/target opus is available")
set(XC_HAVE_CURL "${XC_HAVE_CURL}" CACHE INTERNAL "Whether host/target libcurl is available")

if (NOT DEFINED XC_ENABLE_COMPANION)
    if (XC_TARGET_DESKTOP)
        set(XC_ENABLE_COMPANION OFF)
    else ()
        set(XC_ENABLE_COMPANION ON)
    endif ()
endif ()
if (NOT DEFINED XC_ENABLE_COMPANION_SENDER)
    if (XC_TARGET_WEBOS OR XC_TARGET_DESKTOP)
        set(XC_ENABLE_COMPANION_SENDER 0)
    else ()
        set(XC_ENABLE_COMPANION_SENDER 1)
    endif ()
endif ()
if (NOT DEFINED XC_ENABLE_GOOGLE_CAST)
    if (XC_TARGET_WEBOS OR XC_TARGET_TIZEN OR XC_TARGET_DESKTOP)
        set(XC_ENABLE_GOOGLE_CAST 0)
    else ()
        set(XC_ENABLE_GOOGLE_CAST 1)
    endif ()
endif ()

# Header-only nlohmann/json interface (SYSTEM so third-party headers never trigger -Werror).
add_library(xc_json INTERFACE)
target_include_directories(xc_json SYSTEM INTERFACE ${TP}/libdatachannel/deps/json/include)

if (XC_BUILD_HOST_TESTS)
    enable_testing()
    function(xc_add_host_test name)
        cmake_parse_arguments(ARG "" "" "SOURCES;LIBS;INCLUDES;SYSTEM_INCLUDES" ${ARGN})
        add_executable(${name} ${ARG_SOURCES})
        if (ARG_INCLUDES)
            target_include_directories(${name} PRIVATE ${ARG_INCLUDES})
        endif ()
        if (ARG_SYSTEM_INCLUDES)
            target_include_directories(${name} SYSTEM PRIVATE ${ARG_SYSTEM_INCLUDES})
        endif ()
        target_link_libraries(${name} PRIVATE ${ARG_LIBS})
        target_compile_options(${name} PRIVATE ${XC_WARN_FLAGS} -UNDEBUG)
        add_test(NAME ${name} COMMAND ${name})
    endfunction()
endif ()

# ---- 8 flat hexagonal packages ----------------------------------------------------------------
add_subdirectory(packages/core)
add_subdirectory(packages/storage)
if (XC_ENABLE_COMPANION)
    add_subdirectory(packages/companion)
else ()
    add_library(xc_companion INTERFACE)
endif ()
add_subdirectory(packages/xbox)
add_subdirectory(packages/webrtc)
add_subdirectory(packages/cast)
add_subdirectory(packages/ui)
add_subdirectory(packages/shell)

# Thin INTERFACE umbrella preserving platform composition root link lines.
add_library(xc_shared INTERFACE)
target_link_libraries(xc_shared INTERFACE
    xc_core xc_storage xc_input xc_xbox xc_companion Threads::Threads)
if (TARGET xc_webrtc)
    target_link_libraries(xc_shared INTERFACE xc_webrtc)
else ()
    target_link_libraries(xc_shared INTERFACE xc_webrtc_core)
endif ()
if (XC_ENABLE_GOOGLE_CAST AND TARGET xc_cast)
    target_link_libraries(xc_shared INTERFACE xc_cast)
elseif (XC_ENABLE_GOOGLE_CAST AND TARGET xc_cast_proto)
    target_link_libraries(xc_shared INTERFACE xc_cast_proto)
endif ()
if (XC_TARGET_ANDROID)
    target_link_libraries(xc_shared INTERFACE dl)
endif ()
if (WIN32)
    target_link_libraries(xc_shared INTERFACE ws2_32 shell32 crypt32 iphlpapi advapi32 bcrypt)
endif ()

# ---- target platform entry point --------------------------------------------------------------
if (XC_TARGET_TIZEN)
    # Samsung Emscripten 1.39.4.7's SDL2 2.0.9 port predates SDL_FRect and float render calls.
    set(XC_TIZEN_SDL2_COMPAT "${CMAKE_CURRENT_SOURCE_DIR}/platforms/tizen/compat/sdl2_compat.h")
    target_compile_options(xc_ui PRIVATE -include "${XC_TIZEN_SDL2_COMPAT}")
    target_compile_options(xc_shell PRIVATE -include "${XC_TIZEN_SDL2_COMPAT}")
    add_subdirectory(platforms/tizen)
elseif (XC_TARGET_ANDROID)
    add_subdirectory(platforms/android)
elseif (XC_TARGET_WEBOS)
    add_subdirectory(platforms/webos)
elseif (XC_TARGET_DESKTOP)
    add_subdirectory(platforms/desktop)
else ()
    add_subdirectory(platforms/host)
    if (XC_BUILD_HOST_TESTS)
        add_subdirectory(platforms/webos/tests)
        add_subdirectory(platforms/tizen/tests)
        add_subdirectory(platforms/android/tests)
        add_subdirectory(platforms/desktop)
    endif ()
endif ()
