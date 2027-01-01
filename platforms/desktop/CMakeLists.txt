# Linux Desktop & Steam Deck target adapters, composition root, and host unit tests.
if (XC_TARGET_DESKTOP)
    add_library(xc_platform_desktop STATIC
        adapters/desktop_gamepad_port.cpp
        adapters/desktop_media_sink.cpp
        adapters/desktop_platform_info.cpp
        adapters/desktop_platform_port.cpp
        adapters/desktop_window.cpp
        adapters/ffmpeg_video_decoder.cpp)
    target_include_directories(xc_platform_desktop PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(xc_platform_desktop
        PUBLIC
            xc_core
            xc_media_timing
            xc_platform_primitives
            xc_storage
            xc_ui
            SDL2
            PkgConfig::FFMPEG_AVCODEC
            PkgConfig::FFMPEG_AVUTIL
            PkgConfig::FFMPEG_SWSCALE
            Threads::Threads)
    target_compile_options(xc_platform_desktop PRIVATE ${XC_WARN_FLAGS})

    add_executable(openxcloud-desktop main_desktop.cpp)
    target_include_directories(openxcloud-desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(openxcloud-desktop PRIVATE
        xc_shell xc_ui xc_platform_desktop xc_shared xc_core SDL2)
    target_compile_definitions(openxcloud-desktop PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
    if (XC_PREVIEW_BUILD)
        target_compile_definitions(openxcloud-desktop PRIVATE XC_PREVIEW_BUILD=1)
        if (XC_PREVIEW_LABEL)
            target_compile_definitions(openxcloud-desktop PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
        endif ()
    endif ()
    target_compile_options(openxcloud-desktop PRIVATE ${XC_WARN_FLAGS})
    target_link_options(openxcloud-desktop PRIVATE -Wl,--gc-sections)
endif ()

if (XC_BUILD_HOST_TESTS)
    add_subdirectory(tests)
endif ()
