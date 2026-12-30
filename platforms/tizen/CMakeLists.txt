# Tizen 5.5+ target adapters and composition root, grouped under platforms/tizen/.
add_library(xc_platform_tizen STATIC
    adapters/emss_media_sink.cpp
    adapters/tizen_gamepad_port.cpp
    adapters/tizen_input_map.cpp
    adapters/tizen_platform_info.cpp
    adapters/tizen_platform_port.cpp
    adapters/tizen_window.cpp)
target_include_directories(xc_platform_tizen PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xc_platform_tizen
    PUBLIC xc_core xc_xbox xc_media_timing xc_platform_primitives SDL2
    PRIVATE xc_json)
target_compile_options(xc_platform_tizen PRIVATE ${XC_WARN_FLAGS})

add_executable(xcloud-tizen main_tizen.cpp)
set_target_properties(xcloud-tizen PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_include_directories(xcloud-tizen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xcloud-tizen PRIVATE
    xc_shell xc_ui xc_platform_tizen xc_shared xc_core)
target_compile_definitions(xcloud-tizen PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xcloud-tizen PRIVATE XC_PREVIEW_BUILD=1)
    if (XC_PREVIEW_LABEL)
        target_compile_definitions(xcloud-tizen PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
    endif ()
endif ()
target_compile_options(xcloud-tizen PRIVATE ${XC_WARN_FLAGS})
target_compile_options(xcloud-tizen PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/compat/sdl2_compat.h")

target_link_options(xcloud-tizen PRIVATE
    "SHELL:--pre-js ${CMAKE_CURRENT_SOURCE_DIR}/tizen_runtime.js")

# Tizen runtime assets are preloaded into the Emscripten virtual filesystem.
if (XC_TIZEN_FONT)
    target_link_options(xcloud-tizen PRIVATE "SHELL:--preload-file ${XC_TIZEN_FONT}@/fonts/DejaVuSans.ttf")
endif ()
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app/logo.png")
    target_link_options(xcloud-tizen PRIVATE
        "SHELL:--preload-file ${CMAKE_CURRENT_SOURCE_DIR}/app/logo.png@/logo.png")
endif ()
if (XC_TIZEN_CA_BUNDLE AND EXISTS "${XC_TIZEN_CA_BUNDLE}")
    target_link_options(xcloud-tizen PRIVATE
        "SHELL:--preload-file ${XC_TIZEN_CA_BUNDLE}@/etc/ssl/certs/ca-certificates.crt")
endif ()
