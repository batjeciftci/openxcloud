# Host unit tests for Tizen input mapping, platform info, client certs, and 64-bit atomic safety.
xc_add_host_test(test_tizen
    SOURCES
        test_tizen.cpp
        ../adapters/tizen_input_map.cpp
        ../adapters/tizen_platform_info.cpp
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core xc_xbox xc_platform_primitives Threads::Threads)
