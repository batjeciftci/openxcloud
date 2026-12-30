# Host unit tests for webOS platform adapter logic (evdev, Luna JSON, release/CA parsing).
xc_add_host_test(test_evdev_lifecycle
    SOURCES
        test_evdev_lifecycle.cpp
        ../adapters/evdev/input_evdev.cpp
        ../adapters/evdev/evdev_mapping.cpp
        ../adapters/evdev/gamepad_discovery.cpp
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_webos_release
    SOURCES test_webos_release.cpp
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core)

xc_add_host_test(test_webos_luna
    SOURCES
        test_webos_luna.cpp
        ../adapters/webos_luna.cpp
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core xc_json Threads::Threads)

xc_add_host_test(test_webos_ca_bundle
    SOURCES test_webos_ca_bundle.cpp
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core)

xc_add_host_test(test_webos_output_modules
    SOURCES test_webos_output_modules.cpp
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/..
    LIBS xc_core)
