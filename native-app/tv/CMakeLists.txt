cmake_minimum_required(VERSION 3.16)
project(xcloudnative C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(XC_APP_VERSION "" CACHE STRING "Displayed app version")
if (NOT XC_APP_VERSION AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION" XC_APP_VERSION LIMIT_COUNT 1)
endif ()
if (NOT XC_APP_VERSION)
    set(XC_APP_VERSION "dev")
endif ()

set(TP ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)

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

# Cloud core: auth/token chain, catalog, pure cloud protocol model, cloud session + WebRTC +
# data channels, RTP recovery, Opus decode and input state types. UI/media adapters stay separate.
add_library(xc_core STATIC
    src/http.cpp
    src/auth.cpp
    src/cloud_model.cpp
    src/catalog.cpp
    src/stream.cpp
    src/artwork.cpp
    src/rtp_recovery.cpp
    src/audio_decoder.cpp)
target_include_directories(xc_core PUBLIC src ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_core PUBLIC LibDataChannel::LibDataChannel CURL::libcurl ${XC_OPUS})
target_compile_options(xc_core PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

# On-screen UI: text via stb_truetype, QR codes via Nayuki's qrcodegen, drawn with SDL2.
function(xc_add_ui sdl_target)
    add_library(xc_ui STATIC src/ui.cpp src/screens.cpp src/i18n.cpp ${TP}/qrcodegen/c/qrcodegen.c)
    target_include_directories(xc_ui PUBLIC src)
    target_include_directories(xc_ui SYSTEM PRIVATE ${TP}/stb ${TP}/qrcodegen/c)
    target_compile_definitions(xc_ui PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
    target_link_libraries(xc_ui PUBLIC ${sdl_target})
    set_source_files_properties(src/ui.cpp src/screens.cpp PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-ffunction-sections;-fdata-sections")
endfunction()

if (NOT XC_TARGET_WEBOS)
    add_executable(xcloud-native-host src/main_host.cpp)
    target_link_libraries(xcloud-native-host PRIVATE xc_core)
    target_compile_options(xcloud-native-host PRIVATE -ffunction-sections -fdata-sections)
    return()
endif ()

# ---- webOS (TV) targets ---------------------------------------------------------------------

# SS4S (hardware A/V output via webOS NDL, as used by Moonlight).
set(SS4S_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SS4S_ENABLE_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${TP}/ss4s ss4s EXCLUDE_FROM_ALL)

# SDL2 with the webOS Wayland driver (webosbrew/SDL-webOS release, fetched into third_party/).
# The SDK's own SDL2 only has the dummy video driver, and the TV's system SDL2 is 2.0.4.
set(SDL2_WEBOS_DIR ${TP}/sdl2-webos)
add_library(SDL2 SHARED IMPORTED)
set_target_properties(SDL2 PROPERTIES
        IMPORTED_LOCATION ${SDL2_WEBOS_DIR}/lib/libSDL2-2.0.so.0
        INTERFACE_INCLUDE_DIRECTORIES ${SDL2_WEBOS_DIR}/include)
xc_add_ui(SDL2)

# The app runs bin/xcloud-native directly, so find bundled libs (SDL2, curl, SS4S modules) in ../lib.
# DT_RPATH (not RUNPATH) so it also applies to dlopen()ed SS4S modules' dependencies.
set(CMAKE_SKIP_BUILD_RPATH OFF)
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)
set(CMAKE_INSTALL_RPATH "\$ORIGIN/../lib")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH OFF)

# The TV streaming app + raw-evdev gamepad adapter.
add_executable(xcloud-native src/main_webos.cpp src/input_evdev.cpp)
target_link_libraries(xcloud-native PRIVATE xc_core xc_ui ss4s SDL2 ${CMAKE_DL_LIBS})
target_compile_options(xcloud-native PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)
# Output modules the app ships (tools/stage-app.sh copies the same list); picked at runtime by webOS version.
# webOS 4+ only: ndl-esplayer targets webOS 2.2-3.5 and is incompatible with every 4+ firmware.
set(XC_SS4S_MODULES ndl-webos4 ndl-webos5)
foreach (m ${XC_SS4S_MODULES})
    add_dependencies(xcloud-native ss4s-module-${m})
endforeach ()
# Static C++ runtime: the TV's libstdc++ is old (GCC 6 era), we build with GCC 12.
target_link_options(xcloud-native PRIVATE -Wl,--disable-new-dtags -Wl,--gc-sections -static-libstdc++ -static-libgcc)
