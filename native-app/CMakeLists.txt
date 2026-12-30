cmake_minimum_required(VERSION 3.16)
project(xcloudnative C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(XC_APP_VERSION "" CACHE STRING "Displayed app version")
if (NOT XC_APP_VERSION AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" XC_APP_VERSION LIMIT_COUNT 1)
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
set(XC_TARGET_PLATFORM "" CACHE STRING "Target platform: host, webos, tizen or android (empty = auto)")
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
if (XC_TARGET_PLATFORM STREQUAL "webos")
    set(XC_TARGET_WEBOS ON)
elseif (XC_TARGET_PLATFORM STREQUAL "tizen")
    set(XC_TARGET_TIZEN ON)
elseif (XC_TARGET_PLATFORM STREQUAL "android")
    set(XC_TARGET_ANDROID ON)
elseif (NOT XC_TARGET_PLATFORM STREQUAL "host")
    message(FATAL_ERROR "Unsupported XC_TARGET_PLATFORM='${XC_TARGET_PLATFORM}' (expected host, webos, tizen or android)")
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

set(XC_WARN_FLAGS -Wall -Wextra -ffunction-sections -fdata-sections)
if (XC_WERROR)
    list(APPEND XC_WARN_FLAGS -Werror)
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
    # main-thread host imports share libc socket pointers across instances. The Emscripten
    # 1.39.4.7 preRun warms every pooled Worker and holds calledRun behind a 'pthreads'
    # run dependency until all of them load, so an entry-level Tizen 5.5 TV (Chromium 69,
    # 1.5 GB RAM) must not pre-spawn dozens of Workers. Four pooled Workers cover the permanent
    # startup threads (session teardown, artwork fetch, art decode, guide timer); extra threads
    # spawn dynamically and proxy pthread_create through the main-thread event loop.
    # 64 MiB initial memory with 256 MiB growth cap bounds startup SAB reservation while leaving
    # room for UI textures, the 8 MiB art cache, 16 MiB HTTP response cap and WebRTC buffers.
    # tizen_http.cpp adds the gated Tizen TV fetch and debug-only E2E proxy fallbacks.
    # libdatachannel and Opus are built for wasm by tools/build-deps.sh tizen.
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
elseif (XC_TARGET_WEBOS)
    # libdatachannel + static libopus built by tools/build-deps.sh webos into third_party/install-webos.
    list(APPEND CMAKE_PREFIX_PATH ${LDC_PREFIX})
    find_package(OpenSSL REQUIRED)
    set(LibDataChannel_DIR ${LDC_PREFIX}/lib/cmake/LibDataChannel)
    find_package(LibDataChannel REQUIRED)
    find_package(CURL REQUIRED)
    find_package(PkgConfig REQUIRED)
    set(Opus_DIR ${LDC_PREFIX}/lib/cmake/Opus)
    find_package(Opus REQUIRED)
    set(XC_OPUS Opus::opus)
else ()
    # Host build (test client and/or CTest host suites).
    # Optional host deps (libdatachannel, libcurl, libopus) degrade cleanly for minimal host-test runners.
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

    if (EXISTS "${LDC_PREFIX}/lib/libdatachannel.a")
        set(LibDataChannel_DIR ${LDC_PREFIX}/lib/cmake/LibDataChannel)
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
        set(LibDataChannel_DIR ${LDC_PREFIX}/lib/cmake/LibDataChannel)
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

# Header-only nlohmann/json interface (SYSTEM so third-party headers never break -Werror).
add_library(xc_json INTERFACE)
target_include_directories(xc_json SYSTEM INTERFACE ${TP}/libdatachannel/deps/json/include)

# ---- core ring: pure C++17, platform-agnostic, no third-party headers -------------------------
if (XC_TARGET_WEBOS)
    set(XC_ENABLE_COMPANION_SENDER 0)
else ()
    set(XC_ENABLE_COMPANION_SENDER 1)
endif ()
if (XC_TARGET_WEBOS OR XC_TARGET_TIZEN)
    set(XC_ENABLE_GOOGLE_CAST 0)
else ()
    set(XC_ENABLE_GOOGLE_CAST 1)
endif ()

add_library(xc_core STATIC
    core/application/background_policy.cpp
    core/application/catalog_use_case.cpp
    core/application/companion_protocol.cpp
    core/application/diagnostics_redaction.cpp
    core/application/startup_cache.cpp
    core/application/ui_automation.cpp
    core/application/update_check.cpp)
target_include_directories(xc_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_compile_definitions(xc_core PUBLIC
    XC_ENABLE_COMPANION_SENDER=${XC_ENABLE_COMPANION_SENDER}
    XC_ENABLE_GOOGLE_CAST=${XC_ENABLE_GOOGLE_CAST})
target_compile_options(xc_core PRIVATE ${XC_WARN_FLAGS})

add_custom_target(check-core-boundaries
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/check-core-boundaries.sh ${CMAKE_CURRENT_SOURCE_DIR})
add_dependencies(xc_core check-core-boundaries)

# ---- hexagonal adapter libraries: strict compiler-enforced dependency boundaries --------------
# Storage + platform primitives (adapters/storage/ + adapters/platform/).
add_library(xc_storage STATIC
    adapters/storage/file/account_roster_store.cpp
    adapters/storage/file/atomic_file.cpp
    adapters/storage/file/favorites_store.cpp
    adapters/storage/file/file_storage.cpp
    adapters/storage/file/settings_store.cpp
    adapters/storage/file/startup_cache_store.cpp)
target_include_directories(xc_storage PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_storage PUBLIC xc_core PRIVATE xc_json Threads::Threads)
target_compile_options(xc_storage PRIVATE ${XC_WARN_FLAGS})

# Local diagnostics protocol and bounded ring (adapters/diagnostics/local/).
add_library(xc_diagnostics STATIC
    adapters/diagnostics/local/diagnostics_local.cpp
    adapters/diagnostics/local/diagnostics_protocol.cpp
    adapters/diagnostics/local/diagnostics_ring.cpp)
target_include_directories(xc_diagnostics PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_diagnostics PUBLIC xc_core PRIVATE Threads::Threads)
target_compile_options(xc_diagnostics PRIVATE ${XC_WARN_FLAGS})

# Controller/virtual input routing (adapters/input/, SDL-free so host tests can reuse directly).
add_library(xc_input STATIC
    adapters/input/controller/composite_gamepad_port.cpp
    adapters/input/controller/controller_input_router.cpp
    adapters/input/virtual/virtual_input.cpp)
target_include_directories(xc_input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_input PUBLIC xc_core PRIVATE Threads::Threads)
target_compile_options(xc_input PRIVATE ${XC_WARN_FLAGS})

# Headless UI support units (SDL-free i18n and artwork cache) shared by xc_ui and host tests.
add_library(xc_i18n STATIC adapters/ui/sdl/i18n.cpp)
target_include_directories(xc_i18n PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_i18n PUBLIC xc_core)
target_compile_options(xc_i18n PRIVATE ${XC_WARN_FLAGS})

add_library(xc_artwork STATIC adapters/ui/sdl/artwork.cpp)
target_include_directories(xc_artwork PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_artwork PUBLIC xc_core PRIVATE xc_json Threads::Threads)
target_compile_options(xc_artwork PRIVATE ${XC_WARN_FLAGS})

# Companion LAN transport and crypto (adapters/companion/).
add_library(xc_companion STATIC
    adapters/companion/companion_crypto.cpp
    adapters/companion/companion_lan_addrs.cpp
    adapters/companion/companion_wire.cpp
    adapters/companion/companion_store.cpp
    adapters/companion/posix_companion_service.cpp)
target_include_directories(xc_companion PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_companion PUBLIC xc_core PRIVATE xc_json OpenSSL::Crypto Threads::Threads)
target_compile_options(xc_companion PRIVATE ${XC_WARN_FLAGS})

# Xbox wire protocol + Homebrew update adapters (adapters/protocol/xbox/ + adapters/protocol/update/).
set(XC_XBOX_SOURCES
    adapters/protocol/xbox/artwork_client.cpp
    adapters/protocol/xbox/auth.cpp
    adapters/protocol/xbox/catalog.cpp
    adapters/protocol/xbox/client_cert.cpp
    adapters/protocol/xbox/social_client.cpp
    adapters/protocol/xbox/xbox_protocol.cpp
    adapters/protocol/xbox/xbox_session_wire.cpp
    adapters/protocol/xbox/xbox_input_codec.cpp
    adapters/protocol/xbox/xbox_h264.cpp
    adapters/protocol/update/homebrew_manifest.cpp)
set(XC_XBOX_PRIVATE_LIBS OpenSSL::Crypto Threads::Threads)
if (XC_TARGET_TIZEN)
    list(APPEND XC_XBOX_SOURCES
        tizen/adapters/tizen_http.cpp
        adapters/protocol/update/update_client.cpp)
elseif (XC_HAVE_CURL)
    list(APPEND XC_XBOX_SOURCES
        adapters/protocol/xbox/http.cpp
        adapters/protocol/update/update_client.cpp)
    list(APPEND XC_XBOX_PRIVATE_LIBS CURL::libcurl)
endif ()

add_library(xc_xbox STATIC ${XC_XBOX_SOURCES})
target_include_directories(xc_xbox PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_xbox PUBLIC xc_core xc_json PRIVATE ${XC_XBOX_PRIVATE_LIBS})
target_compile_options(xc_xbox PRIVATE ${XC_WARN_FLAGS})

# WebRTC transport + media timing (adapters/transport/webrtc/ + adapters/media/).
add_library(xc_webrtc_core STATIC
    adapters/transport/webrtc/input_transport.cpp
    adapters/transport/webrtc/rtcp_receiver_tracker.cpp
    adapters/transport/webrtc/session_teardown.cpp)
target_include_directories(xc_webrtc_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_webrtc_core PUBLIC xc_core xc_xbox PRIVATE Threads::Threads)
target_compile_options(xc_webrtc_core PRIVATE ${XC_WARN_FLAGS})

if (XC_HAVE_OPUS)
    add_library(xc_audio_decoder STATIC adapters/transport/webrtc/audio_decoder.cpp)
    target_include_directories(xc_audio_decoder PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(xc_audio_decoder PUBLIC xc_core PRIVATE ${XC_OPUS})
    target_compile_options(xc_audio_decoder PRIVATE ${XC_WARN_FLAGS})
endif ()

if (XC_HAVE_LIBDATACHANNEL)
    add_library(xc_webrtc STATIC
        adapters/transport/webrtc/rtcp_feedback_handler.cpp
        adapters/transport/webrtc/rtp_receive_pipeline.cpp
        adapters/transport/webrtc/rtp_recovery.cpp
        adapters/transport/webrtc/stream.cpp
        adapters/transport/webrtc/stream_input.cpp
        adapters/transport/webrtc/stream_media.cpp
        adapters/transport/webrtc/stream_session.cpp
        adapters/transport/webrtc/stream_session_adapter.cpp)
    target_include_directories(xc_webrtc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(xc_webrtc
        PUBLIC xc_core xc_webrtc_core xc_xbox LibDataChannel::LibDataChannel
        PRIVATE Threads::Threads)
    if (XC_HAVE_OPUS)
        target_link_libraries(xc_webrtc PUBLIC xc_audio_decoder PRIVATE ${XC_OPUS})
    endif ()
    target_compile_options(xc_webrtc PRIVATE ${XC_WARN_FLAGS})
endif ()

# Google Cast adapter (adapters/cast/, compiled only when XC_ENABLE_GOOGLE_CAST=1).
if (XC_ENABLE_GOOGLE_CAST)
    add_library(xc_cast_proto STATIC
        adapters/cast/castv2_proto.cpp
        adapters/cast/castv2_client.cpp
        adapters/cast/mdns_parser.cpp
        adapters/cast/google_cast_input_wire.cpp)
    target_include_directories(xc_cast_proto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(xc_cast_proto PUBLIC XC_GOOGLE_CAST_APP_ID="${XC_GOOGLE_CAST_APP_ID}")
    target_link_libraries(xc_cast_proto PUBLIC xc_core PRIVATE xc_json OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
    target_compile_options(xc_cast_proto PRIVATE ${XC_WARN_FLAGS})

    if (XC_HAVE_LIBDATACHANNEL)
        add_library(xc_cast STATIC adapters/cast/google_cast_service.cpp)
        target_include_directories(xc_cast PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
        target_link_libraries(xc_cast
            PUBLIC xc_core xc_cast_proto
            PRIVATE xc_xbox xc_companion xc_webrtc LibDataChannel::LibDataChannel OpenSSL::SSL OpenSSL::Crypto xc_json Threads::Threads)
        target_compile_options(xc_cast PRIVATE ${XC_WARN_FLAGS})
    endif ()
endif ()

# Thin INTERFACE umbrella preserving existing platform main_*.cpp link lines.
add_library(xc_shared INTERFACE)
target_link_libraries(xc_shared INTERFACE
    xc_core xc_storage xc_diagnostics xc_input xc_xbox xc_companion Threads::Threads)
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

if (NOT XC_TARGET_WEBOS AND NOT XC_TARGET_TIZEN AND NOT XC_TARGET_ANDROID)
    if (XC_HAVE_LIBDATACHANNEL AND XC_HAVE_CURL AND XC_HAVE_OPUS)
        add_executable(xcloud-native-host app/host/main_host.cpp)
        target_include_directories(xcloud-native-host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_link_libraries(xcloud-native-host PRIVATE xc_shared xc_core Threads::Threads)
        target_compile_options(xcloud-native-host PRIVATE ${XC_WARN_FLAGS})
    endif ()
    if (XC_BUILD_HOST_TESTS)
        enable_testing()
        add_subdirectory(tests)
    endif ()
    return()
endif ()

# ---- shared TV shell (SDL2 UI + platform-agnostic app/tv) -------------------------------------
if (XC_TARGET_TIZEN)
    # SDL2 comes from the Emscripten port selected by -s USE_SDL=2.
    add_library(SDL2 INTERFACE IMPORTED)
elseif (XC_TARGET_ANDROID)
    # SDL2 shared library built into third_party/install-android/<abi>.
    add_library(SDL2 SHARED IMPORTED)
    set_target_properties(SDL2 PROPERTIES
        IMPORTED_LOCATION "${LDC_PREFIX}/lib/libSDL2.so"
        INTERFACE_INCLUDE_DIRECTORIES "${LDC_PREFIX}/include;${LDC_PREFIX}/include/SDL2")
else ()
    # SDL2 with the webOS Wayland driver (webosbrew/SDL-webOS release, fetched into third_party/).
    set(SDL2_WEBOS_DIR ${TP}/sdl2-webos)
    add_library(SDL2 SHARED IMPORTED)
    set_target_properties(SDL2 PROPERTIES
            IMPORTED_LOCATION ${SDL2_WEBOS_DIR}/lib/libSDL2-2.0.so.0
            INTERFACE_INCLUDE_DIRECTORIES ${SDL2_WEBOS_DIR}/include)
endif ()

set(XC_UI_CXX_SOURCES
    adapters/ui/sdl/brand_logo_data.cpp
    adapters/ui/sdl/fluent_icons_data.cpp
    adapters/ui/sdl/screens.cpp
    adapters/ui/sdl/screens_boot.cpp
    adapters/ui/sdl/screens_shell.cpp
    adapters/ui/sdl/screens_home.cpp
    adapters/ui/sdl/screens_detail.cpp
    adapters/ui/sdl/screens_library.cpp
    adapters/ui/sdl/screens_consoles.cpp
    adapters/ui/sdl/screens_settings.cpp
    adapters/ui/sdl/screens_pairing.cpp
    adapters/ui/sdl/screens_overlays.cpp
    adapters/ui/sdl/screens_companion.cpp
    adapters/ui/sdl/screens_signin.cpp
    adapters/ui/sdl/ui.cpp)

add_library(xc_ui STATIC
    ${XC_UI_CXX_SOURCES}
    ${TP}/qrcodegen/c/qrcodegen.c)
add_library(xc_ui_sdl ALIAS xc_ui)
target_include_directories(xc_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(xc_ui SYSTEM PRIVATE ${TP}/stb ${TP}/qrcodegen/c)
target_compile_definitions(xc_ui PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xc_ui PRIVATE XC_PREVIEW_BUILD=1)
    if (XC_PREVIEW_LABEL)
        target_compile_definitions(xc_ui PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
    endif()
endif()
target_link_libraries(xc_ui PUBLIC SDL2 xc_core xc_input xc_i18n xc_artwork)
set_source_files_properties(${XC_UI_CXX_SOURCES} PROPERTIES COMPILE_OPTIONS "${XC_WARN_FLAGS}")

set(XC_TV_SHELL_GOOGLE_CAST_SOURCES)
if (XC_ENABLE_GOOGLE_CAST)
    set(XC_TV_SHELL_GOOGLE_CAST_SOURCES app/tv/app_google_cast.cpp)
endif ()

add_library(xc_shell STATIC
    app/tv/tv_app_support.cpp
    app/tv/app_companion.cpp
    ${XC_TV_SHELL_GOOGLE_CAST_SOURCES}
    app/tv/app_lifecycle.cpp
    app/tv/app_pointer.cpp
    app/tv/app_diagnostics_state.cpp
    app/tv/app_diagnostics_capture.cpp
    app/tv/app_artwork.cpp
    app/tv/app_views.cpp
    app/tv/app_navigation.cpp
    app/tv/app_settings.cpp
    app/tv/app_update.cpp
    app/tv/app_pairing.cpp
    app/tv/app_stream.cpp
    app/tv/app_draw.cpp)
add_library(xc_tv_shell ALIAS xc_shell)
target_include_directories(xc_shell PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_shell PUBLIC
    xc_core xc_ui xc_xbox xc_webrtc xc_storage xc_companion xc_diagnostics)
if (XC_ENABLE_GOOGLE_CAST)
    target_link_libraries(xc_shell PUBLIC xc_cast)
endif ()
target_compile_definitions(xc_shell PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xc_shell PRIVATE XC_PREVIEW_BUILD=1)
    if (XC_PREVIEW_LABEL)
        target_compile_definitions(xc_shell PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
    endif()
endif()
target_compile_options(xc_shell PRIVATE ${XC_WARN_FLAGS})

if (XC_TARGET_TIZEN)
    # Samsung Emscripten 1.39.4.7's SDL2 2.0.9 port predates SDL_FRect and float render calls.
    set(XC_TIZEN_SDL2_COMPAT "${CMAKE_CURRENT_SOURCE_DIR}/tizen/compat/sdl2_compat.h")
    target_compile_options(xc_ui PRIVATE -include "${XC_TIZEN_SDL2_COMPAT}")
    target_compile_options(xc_shell PRIVATE -include "${XC_TIZEN_SDL2_COMPAT}")
    add_subdirectory(tizen)
elseif (XC_TARGET_ANDROID)
    add_subdirectory(android)
elseif (XC_TARGET_WEBOS)
    # Optimize cold UI layout, shell control-plane, and companion JSON/socket TUs for size on
    # webOS (< 5 MB IPK budget) while keeping hot media/WebRTC/evdev/glyph rendering at -O2.
    target_compile_options(xc_shell PRIVATE -Os)
    set_property(SOURCE
        core/application/companion_protocol.cpp
        adapters/companion/companion_crypto.cpp
        adapters/companion/companion_lan_addrs.cpp
        adapters/companion/companion_wire.cpp
        adapters/companion/companion_store.cpp
        adapters/companion/posix_companion_service.cpp
        adapters/input/controller/composite_gamepad_port.cpp
        adapters/ui/sdl/i18n.cpp
        adapters/ui/sdl/screens.cpp
        adapters/ui/sdl/screens_boot.cpp
        adapters/ui/sdl/screens_shell.cpp
        adapters/ui/sdl/screens_home.cpp
        adapters/ui/sdl/screens_detail.cpp
        adapters/ui/sdl/screens_library.cpp
        adapters/ui/sdl/screens_consoles.cpp
        adapters/ui/sdl/screens_settings.cpp
        adapters/ui/sdl/screens_pairing.cpp
        adapters/ui/sdl/screens_overlays.cpp
        adapters/ui/sdl/screens_companion.cpp
        adapters/ui/sdl/screens_signin.cpp
        APPEND PROPERTY COMPILE_OPTIONS "-Os")
    add_subdirectory(webos)
endif ()
