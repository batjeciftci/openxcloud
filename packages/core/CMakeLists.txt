# Pure C++17 hexagonal core ring (domain, ports, application).
# Exposes ONLY packages/core/src with zero OS, SDL, JSON, OpenSSL, curl, or libdatachannel deps.
add_library(xc_core STATIC
    src/application/background_policy.cpp
    src/application/catalog_use_case.cpp
    src/application/companion_protocol.cpp
    src/application/diagnostics_redaction.cpp
    src/application/startup_cache.cpp
    src/application/ui_automation.cpp
    src/application/update_check.cpp)
target_include_directories(xc_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(xc_core PUBLIC
    XC_ENABLE_COMPANION_SENDER=${XC_ENABLE_COMPANION_SENDER}
    XC_ENABLE_GOOGLE_CAST=${XC_ENABLE_GOOGLE_CAST})
target_compile_options(xc_core PRIVATE ${XC_WARN_FLAGS})

if (XC_TARGET_WEBOS)
    set_property(SOURCE src/application/companion_protocol.cpp APPEND PROPERTY COMPILE_OPTIONS "-Os")
endif ()

add_custom_target(check-core-boundaries
    COMMAND bash ${CMAKE_SOURCE_DIR}/ci/scripts/check-core-boundaries.sh ${CMAKE_SOURCE_DIR})
add_dependencies(xc_core check-core-boundaries)

if (XC_BUILD_HOST_TESTS)
    # Test fakes are exposed strictly to host unit tests, never to shipping platform binaries.
    add_library(xc_test_fakes INTERFACE)
    target_include_directories(xc_test_fakes INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/tests/fakes)
    target_link_libraries(xc_test_fakes INTERFACE xc_core)

    xc_add_host_test(test_media_sink
        SOURCES tests/test_media_sink.cpp
        INCLUDES
            ${CMAKE_SOURCE_DIR}/platforms/webos
            ${CMAKE_SOURCE_DIR}/packages/webrtc/src/timing
            ${CMAKE_SOURCE_DIR}/packages/storage/src/platform
        SYSTEM_INCLUDES ${TP}/ss4s/include
        LIBS xc_core Threads::Threads)

    xc_add_host_test(test_media_sink_contract
        SOURCES
            tests/test_media_sink_contract.cpp
            ${CMAKE_SOURCE_DIR}/platforms/android/adapters/mediacodec_media_sink_policy.cpp
        INCLUDES
            ${CMAKE_SOURCE_DIR}/platforms/android
            ${CMAKE_SOURCE_DIR}/platforms/tizen
        LIBS xc_core Threads::Threads)

    xc_add_host_test(test_network_policy
        SOURCES tests/test_network_policy.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/packages/webrtc/src
        LIBS xc_core)

    xc_add_host_test(test_bitrate_controller
        SOURCES tests/test_bitrate_controller.cpp
        LIBS xc_core)

    xc_add_host_test(test_media_queue
        SOURCES tests/test_media_queue.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/packages/webrtc/src
        LIBS xc_core Threads::Threads)

    xc_add_host_test(test_ux_controls_hud
        SOURCES tests/test_ux_controls_hud.cpp
        LIBS xc_core)
endif ()
