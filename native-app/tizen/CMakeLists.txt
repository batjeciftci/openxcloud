# Tizen 5.5+ target adapters and composition root, grouped under native-app/tizen/.
add_library(xc_platform_tizen STATIC
    adapters/emss_media_sink.cpp
    adapters/tizen_gamepad_port.cpp
    adapters/tizen_input_map.cpp
    adapters/tizen_platform_info.cpp
    adapters/tizen_platform_port.cpp
    adapters/tizen_window.cpp)
target_include_directories(xc_platform_tizen PUBLIC ${PROJECT_SOURCE_DIR})
target_include_directories(xc_platform_tizen SYSTEM PRIVATE ${TP}/libdatachannel/deps/json/include)
target_link_libraries(xc_platform_tizen PUBLIC xc_core)
target_compile_options(xc_platform_tizen PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)

add_executable(xcloud-tizen main_tizen.cpp)
set_target_properties(xcloud-tizen PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_include_directories(xcloud-tizen PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(xcloud-tizen PRIVATE
    xc_tv_shell xc_ui_sdl xc_platform_tizen xc_shared xc_core)
target_compile_definitions(xcloud-tizen PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
if (XC_PREVIEW_BUILD)
    target_compile_definitions(xcloud-tizen PRIVATE XC_PREVIEW_BUILD=1)
    if (XC_PREVIEW_LABEL)
        target_compile_definitions(xcloud-tizen PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
    endif()
endif()
target_compile_options(xcloud-tizen PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)
target_compile_options(xcloud-tizen PRIVATE -include "${PROJECT_SOURCE_DIR}/tizen/compat/sdl2_compat.h")

# Tizen runtime assets are preloaded into the Emscripten virtual filesystem.
if (XC_TIZEN_FONT)
    target_link_options(xcloud-tizen PRIVATE "SHELL:--preload-file ${XC_TIZEN_FONT}@/fonts/DejaVuSans.ttf")
endif()
if (EXISTS "${PROJECT_SOURCE_DIR}/tizen/app/logo.png")
    target_link_options(xcloud-tizen PRIVATE
        "SHELL:--preload-file ${PROJECT_SOURCE_DIR}/tizen/app/logo.png@/logo.png")
endif()
if (XC_TIZEN_CA_BUNDLE AND EXISTS "${XC_TIZEN_CA_BUNDLE}")
    target_link_options(xcloud-tizen PRIVATE
        "SHELL:--preload-file ${XC_TIZEN_CA_BUNDLE}@/etc/ssl/certs/ca-certificates.crt")
endif()
