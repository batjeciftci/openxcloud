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

set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# Cross builds target the TV; native builds are the desktop protocol-test client.
if (CMAKE_CROSSCOMPILING)
    set(XC_TARGET_WEBOS ON)
    set(LDC_PREFIX ${TP}/install-webos)
else ()
    set(XC_TARGET_WEBOS OFF)
    set(LDC_PREFIX ${TP}/install-host)
endif ()

# libdatachannel (static, built by tools/build-deps.sh into third_party/install-*)
list(APPEND CMAKE_PREFIX_PATH ${LDC_PREFIX})
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
set(LibDataChannel_DIR ${LDC_PREFIX}/lib/cmake/LibDataChannel)
find_package(LibDataChannel REQUIRED)
find_package(CURL REQUIRED)

# Opus decoder: static build in install-webos for the TV, system libopus-dev on the desktop.
find_package(PkgConfig REQUIRED)
if (XC_TARGET_WEBOS)
    set(Opus_DIR ${LDC_PREFIX}/lib/cmake/Opus)
    find_package(Opus REQUIRED)
    set(XC_OPUS Opus::opus)
else ()
    pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
    set(XC_OPUS PkgConfig::OPUS)
endif ()

# ---- core ring: pure C++17, platform-agnostic, no third-party headers -------------------------
add_library(xc_core STATIC
    core/application/background_policy.cpp
    core/application/catalog_use_case.cpp
    core/application/diagnostics_redaction.cpp
    core/application/startup_cache.cpp
    core/application/ui_automation.cpp
    core/application/update_check.cpp)
target_include_directories(xc_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_compile_options(xc_core PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_custom_target(check-core-boundaries
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/check-core-boundaries.sh ${CMAKE_CURRENT_SOURCE_DIR})
add_dependencies(xc_core check-core-boundaries)

# ---- adapters: depend inward on core/ports; allowed to use platform/third-party APIs ----------
add_library(xc_storage_file STATIC
    adapters/storage/file/atomic_file.cpp
    adapters/storage/file/file_storage.cpp
    adapters/storage/file/settings_store.cpp
    adapters/storage/file/startup_cache_store.cpp)
target_include_directories(xc_storage_file PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_storage_file PUBLIC xc_core)
target_compile_options(xc_storage_file PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_library(xc_protocol_xbox STATIC
    adapters/protocol/xbox/artwork_client.cpp
    adapters/protocol/xbox/auth.cpp
    adapters/protocol/xbox/catalog.cpp
    adapters/protocol/xbox/http.cpp
    adapters/protocol/xbox/xbox_protocol.cpp
    adapters/protocol/xbox/xbox_session_wire.cpp
    adapters/protocol/xbox/xbox_input_codec.cpp
    adapters/protocol/xbox/xbox_h264.cpp)
target_include_directories(xc_protocol_xbox PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_protocol_xbox PUBLIC xc_core CURL::libcurl Threads::Threads)
target_compile_options(xc_protocol_xbox PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_library(xc_update STATIC
    adapters/protocol/update/homebrew_manifest.cpp
    adapters/protocol/update/update_client.cpp)
target_include_directories(xc_update PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_update PUBLIC xc_core CURL::libcurl)
target_compile_options(xc_update PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_library(xc_transport_webrtc STATIC
    adapters/transport/webrtc/audio_decoder.cpp
    adapters/transport/webrtc/input_transport.cpp
    adapters/transport/webrtc/rtp_receive_pipeline.cpp
    adapters/transport/webrtc/rtp_recovery.cpp
    adapters/transport/webrtc/session_teardown.cpp
    adapters/transport/webrtc/stream.cpp
    adapters/transport/webrtc/stream_input.cpp
    adapters/transport/webrtc/stream_media.cpp
    adapters/transport/webrtc/stream_session.cpp
    adapters/transport/webrtc/stream_session_adapter.cpp)
target_include_directories(xc_transport_webrtc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_transport_webrtc PUBLIC
    xc_core xc_protocol_xbox LibDataChannel::LibDataChannel ${XC_OPUS} Threads::Threads)
target_compile_options(xc_transport_webrtc PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_library(xc_diagnostics_local STATIC
    adapters/diagnostics/local/diagnostics_local.cpp
    adapters/diagnostics/local/diagnostics_protocol.cpp
    adapters/diagnostics/local/diagnostics_ring.cpp)
target_include_directories(xc_diagnostics_local PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_diagnostics_local PUBLIC xc_core Threads::Threads)
target_compile_options(xc_diagnostics_local PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_library(xc_input_virtual STATIC adapters/input/virtual/virtual_input.cpp)
target_include_directories(xc_input_virtual PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_input_virtual PUBLIC xc_core)
target_compile_options(xc_input_virtual PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_library(xc_input_evdev STATIC
    adapters/input/controller/controller_input_router.cpp
    adapters/input/evdev/evdev_mapping.cpp
    adapters/input/evdev/gamepad_discovery.cpp
    adapters/input/evdev/input_evdev.cpp)
target_include_directories(xc_input_evdev PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_input_evdev PUBLIC xc_core)
target_compile_options(xc_input_evdev PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

if (NOT XC_TARGET_WEBOS)
    add_executable(xcloud-native-host app/host/main_host.cpp)
    target_include_directories(xcloud-native-host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(xcloud-native-host PRIVATE
        xc_transport_webrtc xc_protocol_xbox xc_core xc_storage_file Threads::Threads)
    target_compile_options(xcloud-native-host PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)
    return()
endif ()

# ---- webOS adapters + composition root --------------------------------------------------------
# SS4S (hardware A/V output via webOS NDL, as used by Moonlight).
set(SS4S_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SS4S_ENABLE_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${TP}/ss4s ss4s EXCLUDE_FROM_ALL)

# SDL2 with the webOS Wayland driver (webosbrew/SDL-webOS release, fetched into third_party/).
set(SDL2_WEBOS_DIR ${TP}/sdl2-webos)
add_library(SDL2 SHARED IMPORTED)
set_target_properties(SDL2 PROPERTIES
        IMPORTED_LOCATION ${SDL2_WEBOS_DIR}/lib/libSDL2-2.0.so.0
        INTERFACE_INCLUDE_DIRECTORIES ${SDL2_WEBOS_DIR}/include)

add_library(xc_input_remote STATIC adapters/input/remote/remote_input.cpp)
target_include_directories(xc_input_remote PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_input_remote PUBLIC xc_core SDL2)
target_compile_options(xc_input_remote PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_library(xc_ui_sdl STATIC
    adapters/ui/sdl/artwork.cpp
    adapters/ui/sdl/i18n.cpp
    adapters/ui/sdl/screens.cpp
    adapters/ui/sdl/screens_shell.cpp
    adapters/ui/sdl/screens_home.cpp
    adapters/ui/sdl/screens_library.cpp
    adapters/ui/sdl/screens_consoles.cpp
    adapters/ui/sdl/screens_settings.cpp
    adapters/ui/sdl/screens_pairing.cpp
    adapters/ui/sdl/screens_overlays.cpp
    adapters/ui/sdl/screens_signin.cpp
    adapters/ui/sdl/ui.cpp
    ${TP}/qrcodegen/c/qrcodegen.c)
target_include_directories(xc_ui_sdl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(xc_ui_sdl SYSTEM PRIVATE ${TP}/stb ${TP}/qrcodegen/c)
target_compile_definitions(xc_ui_sdl PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xc_ui_sdl PRIVATE XC_PREVIEW_BUILD=1)
    if (XC_PREVIEW_LABEL)
        target_compile_definitions(xc_ui_sdl PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
    endif()
endif()
target_include_directories(xc_ui_sdl SYSTEM PRIVATE ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_ui_sdl PUBLIC SDL2 xc_core)
set_source_files_properties(
    adapters/ui/sdl/ui.cpp
    adapters/ui/sdl/screens.cpp
    adapters/ui/sdl/screens_shell.cpp
    adapters/ui/sdl/screens_home.cpp
    adapters/ui/sdl/screens_library.cpp
    adapters/ui/sdl/screens_consoles.cpp
    adapters/ui/sdl/screens_settings.cpp
    adapters/ui/sdl/screens_pairing.cpp
    adapters/ui/sdl/screens_overlays.cpp
    adapters/ui/sdl/screens_signin.cpp
    adapters/ui/sdl/artwork.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-ffunction-sections;-fdata-sections")

add_library(xc_platform_webos STATIC
    adapters/platform/webos/sdl_window.cpp
    adapters/platform/webos/ss4s_media_sink.cpp
    adapters/platform/webos/webos_luna.cpp
    adapters/platform/webos/webos_network.cpp
    adapters/platform/webos/webos_platform.cpp
    adapters/platform/webos/webos_screenshot.cpp)
target_include_directories(xc_platform_webos PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(xc_platform_webos SYSTEM PRIVATE ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_platform_webos PUBLIC
    xc_core ss4s SDL2 ${CMAKE_DL_LIBS})
target_compile_options(xc_platform_webos PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

# The app runs bin/xcloud-native directly, so find bundled libs (SDL2, curl, SS4S modules) in ../lib.
# DT_RPATH (not RUNPATH) so it also applies to dlopen()ed SS4S modules' dependencies.
set(CMAKE_SKIP_BUILD_RPATH OFF)
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)
set(CMAKE_INSTALL_RPATH "\$ORIGIN/../lib")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH OFF)

add_executable(xcloud-native
    app/webos/main_webos.cpp
    app/webos/app_webos_support.cpp
    app/webos/app_lifecycle.cpp
    app/webos/app_pointer.cpp
    app/webos/app_diagnostics_state.cpp
    app/webos/app_diagnostics_capture.cpp
    app/webos/app_artwork.cpp
    app/webos/app_views.cpp
    app/webos/app_navigation.cpp
    app/webos/app_settings.cpp
    app/webos/app_update.cpp
    app/webos/app_pairing.cpp
    app/webos/app_stream.cpp
    app/webos/app_draw.cpp)
target_include_directories(xcloud-native PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xcloud-native PRIVATE
    xc_ui_sdl xc_platform_webos xc_input_evdev xc_input_virtual xc_input_remote
    xc_diagnostics_local xc_transport_webrtc xc_update xc_protocol_xbox xc_storage_file xc_core
    ss4s SDL2 ${CMAKE_DL_LIBS})
target_compile_definitions(xcloud-native PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
target_compile_options(xcloud-native PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xcloud-native PRIVATE XC_PREVIEW_BUILD=1)
endif()
# Output modules the app ships (tools/stage-app.sh copies the same list); picked at runtime by webOS version.
# webOS 3.5+ only: ndl-esplayer targets webOS 2.2-3.5; ndl-webos4 covers 3.5-4.x, ndl-webos5 5+.
set(XC_SS4S_MODULES ndl-webos4 ndl-webos5)
foreach (m ${XC_SS4S_MODULES})
    add_dependencies(xcloud-native ss4s-module-${m})
endforeach ()
# Static C++ runtime: the TV's libstdc++ is old (GCC 6 era), we build with GCC 12.
target_link_options(xcloud-native PRIVATE -Wl,--disable-new-dtags -Wl,--gc-sections -static-libstdc++ -static-libgcc)
