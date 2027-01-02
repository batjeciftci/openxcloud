# webOS target adapters and composition root, grouped under platforms/webos/.
# SS4S (hardware A/V output via webOS NDL, as used by Moonlight).
set(SS4S_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SS4S_ENABLE_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${TP}/ss4s ${CMAKE_BINARY_DIR}/ss4s EXCLUDE_FROM_ALL)

add_library(xc_platform_webos STATIC
    adapters/sdl_window.cpp
    adapters/ss4s_media_sink.cpp
    adapters/webos_luna.cpp
    adapters/webos_network.cpp
    adapters/webos_platform.cpp
    adapters/webos_platform_port.cpp
    adapters/webos_screenshot.cpp
    adapters/evdev/evdev_mapping.cpp
    adapters/evdev/gamepad_discovery.cpp
    adapters/evdev/input_evdev.cpp
    adapters/remote/remote_input.cpp)
target_include_directories(xc_platform_webos PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_platform_webos
    PUBLIC xc_core xc_media_timing xc_platform_primitives ss4s SDL2 Threads::Threads ${CMAKE_DL_LIBS}
    PRIVATE xc_json)
target_compile_options(xc_platform_webos PRIVATE ${XC_WARN_FLAGS})

# The app runs bin/xcloud-native directly, so find bundled libs (SDL2, curl, SS4S modules) in ../lib.
# DT_RPATH (not RUNPATH) so it also applies to dlopen()ed SS4S modules' dependencies.
set(CMAKE_SKIP_BUILD_RPATH OFF)
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)
set(CMAKE_INSTALL_RPATH "\$ORIGIN/../lib")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH OFF)

add_executable(xcloud-native main_webos.cpp)
set_target_properties(xcloud-native PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_include_directories(xcloud-native PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xcloud-native PRIVATE
    xc_shell xc_ui xc_platform_webos xc_shared xc_core
    ss4s SDL2 ${CMAKE_DL_LIBS})
target_compile_definitions(xcloud-native PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xcloud-native PRIVATE XC_PREVIEW_BUILD=1)
endif ()
target_compile_options(xcloud-native PRIVATE ${XC_WARN_FLAGS})

# Output modules the app ships (release/scripts/stage-app.sh copies the same list); picked at runtime by webOS version.
# webOS 3.5+ only: ndl-webos4 covers 3.5-4.x, ndl-webos5 5+; lgnc (video) and pulse (audio) are
# SS4S fallbacks for webOS 4 k5lp/k3lp broken-jailer TVs and m16p where NDL DirectMedia fails check.
set(XC_SS4S_MODULES ndl-webos4 ndl-webos5 lgnc pulse)
foreach (m ${XC_SS4S_MODULES})
    add_dependencies(xcloud-native ss4s-module-${m})
    # Hide static archive symbols (e.g. libopus.a in ss4s-ndl-webos5.so) from module .dynsym
    # while keeping explicit SS4S_ModuleOpen_* / SS4S_ModuleCheck_* exports intact.
    target_link_options(ss4s-module-${m} PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL)
endforeach ()

# Optimize OpenXCloud webOS Release targets for size (-Os) to keep the IPK well under the
# 5,000,000-byte Homebrew limit while third_party/install-webos (libdatachannel, libopus NEON)
# stays -O2 via ci/scripts/build-deps.sh.
set(_xc_webos_size_targets
    xc_core xc_storage xc_companion xc_xbox xc_webrtc xc_webrtc_core xc_audio_decoder
    xc_ui xc_artwork xc_i18n xc_input xc_shell
    xc_platform_webos xcloud-native ss4s)
foreach (m ${XC_SS4S_MODULES})
    list(APPEND _xc_webos_size_targets ss4s-module-${m})
endforeach ()
foreach (t ${_xc_webos_size_targets})
    if (TARGET ${t})
        get_target_property(_t_type ${t} TYPE)
        if (NOT _t_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_options(${t} PRIVATE $<$<CONFIG:Release>:-Os>)
        endif ()
    endif ()
endforeach ()
# Static C++ runtime: the TV's libstdc++ is old (GCC 6 era), we build with GCC 12.
target_link_options(xcloud-native PRIVATE -Wl,--disable-new-dtags -Wl,--gc-sections -static-libstdc++ -static-libgcc)
