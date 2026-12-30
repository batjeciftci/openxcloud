# Host C++ unit and integration test suites registered with CTest.
# Reuses compiled hexagonal static libraries (xc_core, xc_xbox, xc_webrtc, xc_cast, xc_companion,
# xc_storage, xc_diagnostics, xc_input, xc_i18n, xc_artwork) for fast incremental rebuilds.

function(xc_add_host_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS;SYSTEM_INCLUDES" ${ARGN})
    add_executable(${name} ${ARG_SOURCES})
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR})
    if (ARG_SYSTEM_INCLUDES)
        target_include_directories(${name} SYSTEM PRIVATE ${ARG_SYSTEM_INCLUDES})
    endif ()
    target_link_libraries(${name} PRIVATE ${ARG_LIBS})
    target_compile_options(${name} PRIVATE ${XC_WARN_FLAGS} -UNDEBUG)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

xc_add_host_test(test_xbox_protocol
    SOURCES
        test_xbox_protocol.cpp
        ../webos/adapters/evdev/gamepad_discovery.cpp
    LIBS xc_xbox xc_core)

xc_add_host_test(test_application
    SOURCES test_application.cpp
    LIBS xc_core xc_storage xc_i18n xc_json Threads::Threads)

xc_add_host_test(test_startup_cache
    SOURCES test_startup_cache.cpp
    LIBS xc_core xc_storage xc_artwork xc_json Threads::Threads)

xc_add_host_test(test_favorites
    SOURCES test_favorites.cpp
    LIBS xc_core xc_storage xc_json)

xc_add_host_test(test_account_roster
    SOURCES test_account_roster.cpp
    LIBS xc_core xc_storage xc_json)

xc_add_host_test(test_media_sink
    SOURCES test_media_sink.cpp
    SYSTEM_INCLUDES ${TP}/ss4s/include
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_media_sink_contract
    SOURCES
        test_media_sink_contract.cpp
        ../android/adapters/mediacodec_media_sink_policy.cpp
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_network_policy
    SOURCES test_network_policy.cpp
    LIBS xc_core)

xc_add_host_test(test_rtcp_tracker
    SOURCES test_rtcp_tracker.cpp
    LIBS xc_webrtc_core xc_core)

xc_add_host_test(test_media_queue
    SOURCES test_media_queue.cpp
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_update_check
    SOURCES test_update_check.cpp
    LIBS xc_core xc_xbox xc_storage xc_i18n)

xc_add_host_test(test_diagnostics
    SOURCES test_diagnostics.cpp
    LIBS xc_core xc_diagnostics Threads::Threads)

xc_add_host_test(test_companion_protocol
    SOURCES test_companion_protocol.cpp
    LIBS xc_core xc_companion xc_storage xc_json OpenSSL::Crypto Threads::Threads)

xc_add_host_test(test_companion_socket_e2e
    SOURCES test_companion_socket_e2e.cpp
    LIBS xc_core xc_companion xc_storage xc_json OpenSSL::Crypto Threads::Threads)

xc_add_host_test(test_mdns_parser
    SOURCES test_mdns_parser.cpp
    LIBS xc_core xc_cast_proto)

xc_add_host_test(test_castv2_proto
    SOURCES test_castv2_proto.cpp
    LIBS xc_core xc_cast_proto xc_json OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

xc_add_host_test(test_ui_shape
    SOURCES test_ui_shape.cpp
    SYSTEM_INCLUDES ${TP}/stb
    LIBS xc_core)

xc_add_host_test(test_ui_cache
    SOURCES test_ui_cache.cpp
    LIBS xc_core)

xc_add_host_test(test_log_queue
    SOURCES test_log_queue.cpp
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_session_teardown
    SOURCES test_session_teardown.cpp
    LIBS xc_core xc_webrtc_core Threads::Threads)

xc_add_host_test(test_input
    SOURCES
        test_input.cpp
        ../webos/adapters/evdev/evdev_mapping.cpp
    LIBS xc_core xc_input xc_webrtc_core xc_xbox Threads::Threads)

xc_add_host_test(test_evdev_lifecycle
    SOURCES
        test_evdev_lifecycle.cpp
        ../webos/adapters/evdev/input_evdev.cpp
        ../webos/adapters/evdev/evdev_mapping.cpp
        ../webos/adapters/evdev/gamepad_discovery.cpp
    LIBS xc_core Threads::Threads)

xc_add_host_test(test_webos_release
    SOURCES test_webos_release.cpp
    LIBS xc_core)

xc_add_host_test(test_webos_luna
    SOURCES
        test_webos_luna.cpp
        ../webos/adapters/webos_luna.cpp
    LIBS xc_core xc_json Threads::Threads)

xc_add_host_test(test_catalog
    SOURCES test_catalog.cpp
    LIBS xc_core xc_xbox Threads::Threads)

xc_add_host_test(test_webos_ca_bundle
    SOURCES test_webos_ca_bundle.cpp
    LIBS xc_core)

xc_add_host_test(test_auth
    SOURCES test_auth.cpp
    LIBS xc_core xc_xbox Threads::Threads)

xc_add_host_test(test_tizen
    SOURCES
        test_tizen.cpp
        ../tizen/adapters/tizen_input_map.cpp
        ../tizen/adapters/tizen_platform_info.cpp
    LIBS xc_core xc_xbox Threads::Threads)

xc_add_host_test(test_android_platform
    SOURCES
        test_android_platform.cpp
        ../android/adapters/android_platform_info.cpp
        ../android/adapters/android_input_map.cpp
        ../android/adapters/mediacodec_media_sink_policy.cpp
        ../android/adapters/android_debug_bridge.cpp
    LIBS xc_core xc_diagnostics Threads::Threads)

xc_add_host_test(test_android_audio_ring
    SOURCES
        test_android_audio_ring.cpp
        ../android/adapters/android_audio_ring.cpp
        ../android/adapters/mediacodec_media_sink_policy.cpp
    LIBS xc_core Threads::Threads)

if (XC_HAVE_OPUS)
    xc_add_host_test(test_audio_decoder
        SOURCES test_audio_decoder.cpp
        LIBS xc_core xc_audio_decoder ${XC_OPUS})
else ()
    message(STATUS "Skipping test_audio_decoder: libopus missing")
endif ()

if (XC_HAVE_LIBDATACHANNEL)
    xc_add_host_test(test_rtp_recovery
        SOURCES test_rtp_recovery.cpp
        LIBS xc_core xc_webrtc Threads::Threads)

    xc_add_host_test(test_rtp_receive_pipeline
        SOURCES test_rtp_receive_pipeline.cpp
        LIBS xc_core xc_webrtc Threads::Threads)

    if (XC_HAVE_CURL AND XC_ENABLE_GOOGLE_CAST)
        xc_add_host_test(test_google_cast_service
            SOURCES test_google_cast_service.cpp
            LIBS xc_core xc_cast xc_xbox xc_companion xc_webrtc Threads::Threads)
    endif ()
else ()
    message(STATUS "Skipping RTP/Google Cast service host tests: third_party/install-host/lib/libdatachannel.a missing")
endif ()
