# Companion LAN protocol transport, pairing crypto, and trusted-device store.
add_library(xc_companion STATIC
    src/companion_crypto.cpp
    src/companion_lan_addrs.cpp
    src/companion_wire.cpp
    src/companion_wire_encode.cpp
    src/companion_store.cpp
    src/companion_socket_ops.cpp
    src/posix_companion_service.cpp
    src/companion_service_lifecycle.cpp
    src/companion_rpc_dispatch.cpp
    src/companion_rpc_server.cpp
    src/companion_pairing_client.cpp
    src/companion_rpc_client.cpp
    src/companion_udp_controller.cpp)
target_include_directories(xc_companion PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xc_companion PUBLIC xc_core PRIVATE xc_json OpenSSL::Crypto Threads::Threads)
target_compile_options(xc_companion PRIVATE ${XC_WARN_FLAGS})

if (XC_TARGET_WEBOS)
    target_compile_options(xc_companion PRIVATE -Os)
endif ()

if (XC_BUILD_HOST_TESTS)
    xc_add_host_test(test_companion_protocol
        SOURCES tests/test_companion_protocol.cpp
        LIBS xc_core xc_companion xc_storage xc_test_fakes xc_json OpenSSL::Crypto Threads::Threads)

    xc_add_host_test(test_companion_socket_e2e
        SOURCES tests/test_companion_socket_e2e.cpp
        LIBS xc_core xc_companion xc_storage xc_json OpenSSL::Crypto Threads::Threads)
endif ()
