# Host unit tests for Android platform logic, debug bridge, touch controls, and AAudio SPSC ring.
xc_add_host_test(test_android_platform
    SOURCES
        test_android_platform.cpp
        ../adapters/android_platform_info.cpp
        ../adapters/android_input_map.cpp
        ../adapters/mediacodec_media_sink_policy.cpp
        ../adapters/android_debug_bridge.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_SOURCE_DIR}/packages/ui/src
    LIBS xc_core xc_storage Threads::Threads)

xc_add_host_test(test_android_audio_ring
    SOURCES
        test_android_audio_ring.cpp
        ../adapters/android_audio_ring.cpp
        ../adapters/mediacodec_media_sink_policy.cpp
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core Threads::Threads)
