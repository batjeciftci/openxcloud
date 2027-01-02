# Pure host unit tests for Cross-OS Desktop media sink policy, audio ring, platform info,
# keyboard virtual controller, and OS credential store wrapper.
xc_add_host_test(test_desktop_media_sink
    SOURCES
        test_desktop_media_sink.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_desktop_platform
    SOURCES
        test_desktop_platform.cpp
        ../adapters/desktop_platform_info.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_desktop_keyboard_pad
    SOURCES
        test_desktop_keyboard_pad.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_desktop_secure_storage
    SOURCES
        test_desktop_secure_storage.cpp
        ../adapters/desktop_secure_storage.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core Threads::Threads ${CMAKE_DL_LIBS})

xc_add_host_test(test_desktop_video_upscaler
    SOURCES
        test_desktop_video_upscaler.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core Threads::Threads)
