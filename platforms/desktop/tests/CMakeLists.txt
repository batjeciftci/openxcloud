# Pure host unit tests for Linux Desktop media sink policy, audio ring, and platform info.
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
