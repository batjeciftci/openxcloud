# Cross-OS Desktop (Linux, macOS, Windows) target adapters, composition root, and host unit tests.
if (XC_TARGET_DESKTOP)
    add_library(xc_platform_desktop STATIC
        adapters/desktop_gamepad_port.cpp
        adapters/desktop_media_sink.cpp
        adapters/desktop_platform_info.cpp
        adapters/desktop_platform_port.cpp
        adapters/desktop_secure_storage.cpp
        adapters/desktop_video_upscaler.cpp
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
            xc_ffmpeg
            Threads::Threads)
    if (APPLE)
        find_library(APPLE_SECURITY_FRAMEWORK Security REQUIRED)
        find_library(APPLE_COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
        find_library(APPLE_VIDEOTOOLBOX_FRAMEWORK VideoToolbox REQUIRED)
        find_library(APPLE_COREMEDIA_FRAMEWORK CoreMedia REQUIRED)
        find_library(APPLE_COREVIDEO_FRAMEWORK CoreVideo REQUIRED)
        target_link_libraries(xc_platform_desktop PUBLIC
            ${APPLE_SECURITY_FRAMEWORK}
            ${APPLE_COREFOUNDATION_FRAMEWORK}
            ${APPLE_VIDEOTOOLBOX_FRAMEWORK}
            ${APPLE_COREMEDIA_FRAMEWORK}
            ${APPLE_COREVIDEO_FRAMEWORK})
    elseif (WIN32)
        target_link_libraries(xc_platform_desktop PUBLIC
            ws2_32 shell32 crypt32 iphlpapi advapi32 bcrypt)
    else ()
        target_link_libraries(xc_platform_desktop PRIVATE ${CMAKE_DL_LIBS})
    endif ()
    target_compile_options(xc_platform_desktop PRIVATE ${XC_WARN_FLAGS})

    set(XC_DESKTOP_EXE_SOURCES main_desktop.cpp)
    if (WIN32)
        list(APPEND XC_DESKTOP_EXE_SOURCES app/openxcloud-desktop.rc)
        add_executable(openxcloud-desktop WIN32 ${XC_DESKTOP_EXE_SOURCES})
        target_compile_definitions(openxcloud-desktop PRIVATE XC_WIN32_GUI_SUBSYSTEM=1)
        if (MINGW)
            target_link_options(openxcloud-desktop PRIVATE -municode)
        endif ()
    else ()
        add_executable(openxcloud-desktop ${XC_DESKTOP_EXE_SOURCES})
    endif ()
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
    if (APPLE)
        target_link_options(openxcloud-desktop PRIVATE -Wl,-dead_strip)
    elseif (NOT MSVC)
        target_link_options(openxcloud-desktop PRIVATE -Wl,--gc-sections)
    endif ()
endif ()

if (XC_BUILD_HOST_TESTS)
    add_subdirectory(tests)
endif ()
