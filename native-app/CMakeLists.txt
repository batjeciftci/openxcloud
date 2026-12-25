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

# Target platform: cross builds default to webOS; native builds are host tools/test client.
set(XC_TARGET_PLATFORM "" CACHE STRING "Target platform: host, webos or tizen (empty = webos when cross-compiling)")
if (NOT XC_TARGET_PLATFORM)
    if (EMSCRIPTEN)
        set(XC_TARGET_PLATFORM tizen)
    elseif (CMAKE_CROSSCOMPILING)
        set(XC_TARGET_PLATFORM webos)
    else ()
        set(XC_TARGET_PLATFORM host)
    endif ()
endif ()
string(TOLOWER "${XC_TARGET_PLATFORM}" XC_TARGET_PLATFORM)
set(XC_TARGET_WEBOS OFF)
set(XC_TARGET_TIZEN OFF)
if (XC_TARGET_PLATFORM STREQUAL "webos")
    set(XC_TARGET_WEBOS ON)
elseif (XC_TARGET_PLATFORM STREQUAL "tizen")
    set(XC_TARGET_TIZEN ON)
elseif (NOT XC_TARGET_PLATFORM STREQUAL "host")
    message(FATAL_ERROR "Unsupported XC_TARGET_PLATFORM='${XC_TARGET_PLATFORM}' (expected host, webos or tizen)")
endif ()

if (XC_TARGET_WEBOS)
    set(LDC_PREFIX ${TP}/install-webos)
elseif (XC_TARGET_TIZEN)
    set(LDC_PREFIX ${TP}/install-tizen)
else ()
    set(LDC_PREFIX ${TP}/install-host)
endif ()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

if (XC_TARGET_TIZEN)
    # Emscripten ports supply SDL2, OpenSSL and curl (native tizentvwasm sockets on real TVs);
    # tizen/adapters/tizen_http.cpp adds the debug-only E2E fetch proxy fallback when native
    # sockets are absent. libdatachannel and Opus are built for wasm by tools/build-deps.sh tizen.
    set(XC_TIZEN_EMCC_FLAGS "-D_GNU_SOURCE -pthread -s USE_SDL=2 -s USE_CURL=1 -s USE_CRYPTO=1 -s USE_SSL=1 -s USE_PTHREADS=1 -s DISABLE_EXCEPTION_CATCHING=0 -s ENVIRONMENT_MAY_BE_TIZEN=1 -s ALLOW_MEMORY_GROWTH=1 -s WASM_MEM_MAX=1073741824 -s TOTAL_MEMORY=134217728 -s FORCE_FILESYSTEM=1")
    string(APPEND CMAKE_C_FLAGS " ${XC_TIZEN_EMCC_FLAGS}")
    string(APPEND CMAKE_CXX_FLAGS " ${XC_TIZEN_EMCC_FLAGS}")
    string(APPEND CMAKE_EXE_LINKER_FLAGS " -lidbfs.js")
    add_library(CURL::libcurl INTERFACE IMPORTED)
    add_library(LibDataChannel::LibDataChannel STATIC IMPORTED)
    set_target_properties(LibDataChannel::LibDataChannel PROPERTIES
        IMPORTED_LOCATION "${TP}/install-tizen/lib/libdatachannel.a"
        INTERFACE_INCLUDE_DIRECTORIES "${TP}/libdatachannel/include;${TP}/libdatachannel/deps/json/include;${TP}/install-tizen/include"
        INTERFACE_LINK_LIBRARIES "${TP}/install-tizen/lib/libjuice.a;${TP}/install-tizen/lib/libsrtp2.a;${TP}/install-tizen/lib/libusrsctp.a")
    add_library(Opus::opus STATIC IMPORTED)
    set_target_properties(Opus::opus PROPERTIES
        IMPORTED_LOCATION "${TP}/install-tizen/lib/libopus.a"
        INTERFACE_INCLUDE_DIRECTORIES "${TP}/install-tizen/include")
    set(XC_OPUS Opus::opus)
else ()
    # libdatachannel (static, built by tools/build-deps.sh into third_party/install-*)
    list(APPEND CMAKE_PREFIX_PATH ${LDC_PREFIX})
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

# ---- shared adapters: inward on core/ports; platform-independent protocol/transport/storage ----
if (XC_TARGET_TIZEN)
    set(XC_HTTP_SOURCE tizen/adapters/tizen_http.cpp)
    set(XC_CURL_LIB)
else ()
    set(XC_HTTP_SOURCE adapters/protocol/xbox/http.cpp)
    set(XC_CURL_LIB CURL::libcurl)
endif ()

add_library(xc_shared STATIC
    adapters/storage/file/atomic_file.cpp
    adapters/storage/file/file_storage.cpp
    adapters/storage/file/settings_store.cpp
    adapters/storage/file/startup_cache_store.cpp
    adapters/protocol/xbox/artwork_client.cpp
    adapters/protocol/xbox/auth.cpp
    adapters/protocol/xbox/catalog.cpp
    ${XC_HTTP_SOURCE}
    adapters/protocol/xbox/social_client.cpp
    adapters/protocol/xbox/xbox_protocol.cpp
    adapters/protocol/xbox/xbox_session_wire.cpp
    adapters/protocol/xbox/xbox_input_codec.cpp
    adapters/protocol/xbox/xbox_h264.cpp
    adapters/protocol/update/homebrew_manifest.cpp
    adapters/protocol/update/update_client.cpp
    adapters/transport/webrtc/audio_decoder.cpp
    adapters/transport/webrtc/input_transport.cpp
    adapters/transport/webrtc/rtp_receive_pipeline.cpp
    adapters/transport/webrtc/rtp_recovery.cpp
    adapters/transport/webrtc/session_teardown.cpp
    adapters/transport/webrtc/stream.cpp
    adapters/transport/webrtc/stream_input.cpp
    adapters/transport/webrtc/stream_media.cpp
    adapters/transport/webrtc/stream_session.cpp
    adapters/transport/webrtc/stream_session_adapter.cpp
    adapters/diagnostics/local/diagnostics_local.cpp
    adapters/diagnostics/local/diagnostics_protocol.cpp
    adapters/diagnostics/local/diagnostics_ring.cpp
    adapters/input/controller/controller_input_router.cpp
    adapters/input/virtual/virtual_input.cpp)
target_include_directories(xc_shared PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_shared PUBLIC
    xc_core ${XC_CURL_LIB} LibDataChannel::LibDataChannel ${XC_OPUS} Threads::Threads)
target_compile_options(xc_shared PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

if (NOT XC_TARGET_WEBOS AND NOT XC_TARGET_TIZEN)
    add_executable(xcloud-native-host app/host/main_host.cpp)
    target_include_directories(xcloud-native-host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(xcloud-native-host PRIVATE xc_shared xc_core Threads::Threads)
    target_compile_options(xcloud-native-host PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)
    return()
endif ()

# ---- shared TV shell (SDL2 UI + platform-agnostic app/tv) -------------------------------------
if (XC_TARGET_TIZEN)
    # SDL2 comes from the Emscripten port selected by -s USE_SDL=2.
    add_library(SDL2 INTERFACE IMPORTED)
else ()
    # SDL2 with the webOS Wayland driver (webosbrew/SDL-webOS release, fetched into third_party/).
    set(SDL2_WEBOS_DIR ${TP}/sdl2-webos)
    add_library(SDL2 SHARED IMPORTED)
    set_target_properties(SDL2 PROPERTIES
            IMPORTED_LOCATION ${SDL2_WEBOS_DIR}/lib/libSDL2-2.0.so.0
            INTERFACE_INCLUDE_DIRECTORIES ${SDL2_WEBOS_DIR}/include)
endif ()

add_library(xc_ui_sdl STATIC
    adapters/ui/sdl/artwork.cpp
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
    adapters/ui/sdl/screens_signin.cpp
    adapters/ui/sdl/ui.cpp
    ${TP}/qrcodegen/c/qrcodegen.c)
target_include_directories(xc_ui_sdl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(xc_ui_sdl SYSTEM PRIVATE
    ${TP}/stb ${TP}/qrcodegen/c ${TP}/libdatachannel/deps/json/include)
target_compile_definitions(xc_ui_sdl PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xc_ui_sdl PRIVATE XC_PREVIEW_BUILD=1)
    if (XC_PREVIEW_LABEL)
        target_compile_definitions(xc_ui_sdl PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
    endif()
endif()
target_link_libraries(xc_ui_sdl PUBLIC SDL2 xc_core)
set_source_files_properties(
    adapters/ui/sdl/ui.cpp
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
    adapters/ui/sdl/screens_signin.cpp
    adapters/ui/sdl/artwork.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-ffunction-sections;-fdata-sections")

add_library(xc_tv_shell STATIC
    app/tv/tv_app_support.cpp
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
target_include_directories(xc_tv_shell PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_tv_shell PUBLIC xc_ui_sdl xc_shared xc_core)
target_compile_definitions(xc_tv_shell PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xc_tv_shell PRIVATE XC_PREVIEW_BUILD=1)
    if (XC_PREVIEW_LABEL)
        target_compile_definitions(xc_tv_shell PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
    endif()
endif()
target_compile_options(xc_tv_shell PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

if (XC_TARGET_TIZEN)
    # Samsung Emscripten 1.39.4.7's SDL2 2.0.9 port predates SDL_FRect and float render calls.
    set(XC_TIZEN_SDL2_COMPAT "${CMAKE_CURRENT_SOURCE_DIR}/tizen/compat/sdl2_compat.h")
    target_compile_options(xc_ui_sdl PRIVATE -include "${XC_TIZEN_SDL2_COMPAT}")
    target_compile_options(xc_tv_shell PRIVATE -include "${XC_TIZEN_SDL2_COMPAT}")
    add_subdirectory(tizen)
elseif (XC_TARGET_WEBOS)
    add_subdirectory(webos)
endif ()
