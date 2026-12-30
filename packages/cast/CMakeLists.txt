# Google Cast discovery (mDNS), CASTV2 TLS client, input wire, and WebRTC cast session service.
if (NOT XC_ENABLE_GOOGLE_CAST)
    return()
endif ()

add_library(xc_cast_proto STATIC
    src/castv2_proto.cpp
    src/castv2_client.cpp
    src/mdns_parser.cpp
    src/google_cast_input_wire.cpp)
target_include_directories(xc_cast_proto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(xc_cast_proto PUBLIC XC_GOOGLE_CAST_APP_ID="${XC_GOOGLE_CAST_APP_ID}")
target_link_libraries(xc_cast_proto PUBLIC xc_core PRIVATE xc_json OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
target_compile_options(xc_cast_proto PRIVATE ${XC_WARN_FLAGS})

if (XC_HAVE_LIBDATACHANNEL)
    add_library(xc_cast STATIC
        src/google_cast_service.cpp
        src/cast_discovery.cpp
        src/cast_xbox_http.cpp
        src/cast_xbox_signaler.cpp
        src/cast_input_worker.cpp)
    target_include_directories(xc_cast PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(xc_cast
        PUBLIC xc_core xc_cast_proto
        PRIVATE xc_xbox xc_companion xc_webrtc LibDataChannel::LibDataChannel OpenSSL::SSL OpenSSL::Crypto xc_json Threads::Threads)
    target_compile_options(xc_cast PRIVATE ${XC_WARN_FLAGS})
endif ()

if (XC_BUILD_HOST_TESTS)
    xc_add_host_test(test_mdns_parser
        SOURCES tests/test_mdns_parser.cpp
        LIBS xc_core xc_cast_proto)

    xc_add_host_test(test_castv2_proto
        SOURCES tests/test_castv2_proto.cpp
        LIBS xc_core xc_cast_proto xc_json OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

    if (XC_HAVE_LIBDATACHANNEL AND XC_HAVE_CURL)
        xc_add_host_test(test_google_cast_service
            SOURCES tests/test_google_cast_service.cpp
            LIBS xc_core xc_cast xc_xbox xc_companion xc_webrtc Threads::Threads)
    endif ()
endif ()
