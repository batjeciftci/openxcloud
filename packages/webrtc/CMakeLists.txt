# WebRTC media/input transport, RTP recovery/pipeline, Opus decoder, and feed timing.
add_library(xc_media_timing INTERFACE)
target_include_directories(xc_media_timing INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src/timing)
target_link_libraries(xc_media_timing INTERFACE xc_core xc_platform_primitives)

add_library(xc_webrtc_core STATIC
    src/input_transport.cpp
    src/rtcp_receiver_tracker.cpp
    src/session_teardown.cpp)
target_include_directories(xc_webrtc_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xc_webrtc_core PUBLIC xc_core xc_xbox xc_media_timing PRIVATE Threads::Threads)
target_compile_options(xc_webrtc_core PRIVATE ${XC_WARN_FLAGS})

if (XC_HAVE_OPUS)
    add_library(xc_audio_decoder STATIC src/audio_decoder.cpp)
    target_include_directories(xc_audio_decoder PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(xc_audio_decoder PUBLIC xc_core PRIVATE ${XC_OPUS})
    target_compile_options(xc_audio_decoder PRIVATE ${XC_WARN_FLAGS})
endif ()

if (XC_HAVE_LIBDATACHANNEL)
    add_library(xc_webrtc STATIC
        src/rtcp_feedback_handler.cpp
        src/rtp_receive_pipeline.cpp
        src/rtp_recovery.cpp
        src/stream.cpp
        src/stream_input.cpp
        src/stream_media.cpp
        src/stream_session.cpp
        src/stream_session_adapter.cpp)
    target_include_directories(xc_webrtc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(xc_webrtc
        PUBLIC xc_core xc_webrtc_core xc_xbox xc_media_timing xc_platform_primitives LibDataChannel::LibDataChannel
        PRIVATE Threads::Threads)
    if (XC_HAVE_OPUS)
        target_link_libraries(xc_webrtc PUBLIC xc_audio_decoder PRIVATE ${XC_OPUS})
    endif ()
    target_compile_options(xc_webrtc PRIVATE ${XC_WARN_FLAGS})
endif ()

if (XC_BUILD_HOST_TESTS)
    xc_add_host_test(test_rtcp_tracker
        SOURCES tests/test_rtcp_tracker.cpp
        LIBS xc_webrtc_core xc_core)

    xc_add_host_test(test_audio_jitter_policy
        SOURCES tests/test_audio_jitter_policy.cpp
        LIBS xc_webrtc_core xc_core)

    xc_add_host_test(test_session_teardown
        SOURCES tests/test_session_teardown.cpp
        LIBS xc_core xc_webrtc_core Threads::Threads)

    xc_add_host_test(test_sdp_video_offer
        SOURCES tests/test_sdp_video_offer.cpp
        LIBS xc_core xc_webrtc_core xc_xbox)

    if (XC_HAVE_OPUS)
        xc_add_host_test(test_audio_decoder
            SOURCES tests/test_audio_decoder.cpp
            LIBS xc_core xc_audio_decoder ${XC_OPUS})
    else ()
        message(STATUS "Skipping test_audio_decoder: libopus missing")
    endif ()

    if (XC_HAVE_LIBDATACHANNEL)
        xc_add_host_test(test_rtp_recovery
            SOURCES tests/test_rtp_recovery.cpp
            LIBS xc_core xc_webrtc Threads::Threads)

        xc_add_host_test(test_rtp_receive_pipeline
            SOURCES tests/test_rtp_receive_pipeline.cpp
            LIBS xc_core xc_webrtc Threads::Threads)

        xc_add_host_test(test_stream_stop
            SOURCES tests/test_stream_stop.cpp
            LIBS xc_core xc_webrtc Threads::Threads)

        xc_add_host_test(test_audio_jitter_stream
            SOURCES tests/test_audio_jitter_stream.cpp
            LIBS xc_core xc_webrtc Threads::Threads)
    else ()
        message(STATUS "Skipping RTP host tests: third_party/install-host/lib/libdatachannel.a missing")
    endif ()
endif ()
