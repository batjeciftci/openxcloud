# Xbox Cloud / Remote Play wire protocol, HTTP/auth/catalog/social clients, and update manifest.
set(XC_XBOX_SOURCES
    src/artwork_client.cpp
    src/auth.cpp
    src/auth_device_code.cpp
    src/auth_token_exchange.cpp
    src/auth_session.cpp
    src/catalog.cpp
    src/client_cert.cpp
    src/social_client.cpp
    src/xbox_protocol.cpp
    src/xbox_session_wire.cpp
    src/xbox_input_codec.cpp
    src/xbox_h264.cpp
    src/homebrew_manifest.cpp)
set(XC_XBOX_PRIVATE_LIBS OpenSSL::Crypto Threads::Threads)

if (XC_TARGET_TIZEN)
    set(XC_TIZEN_HTTP_SRC ${CMAKE_SOURCE_DIR}/platforms/tizen/adapters/tizen_http.cpp)
    list(APPEND XC_XBOX_SOURCES ${XC_TIZEN_HTTP_SRC} src/update_client.cpp)
    set_source_files_properties(${XC_TIZEN_HTTP_SRC} PROPERTIES
        INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/platforms/tizen")
elseif (XC_HAVE_CURL)
    list(APPEND XC_XBOX_SOURCES src/http.cpp src/update_client.cpp)
    list(APPEND XC_XBOX_PRIVATE_LIBS CURL::libcurl)
endif ()

add_library(xc_xbox STATIC ${XC_XBOX_SOURCES})
target_include_directories(xc_xbox PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xc_xbox PUBLIC xc_core xc_json PRIVATE ${XC_XBOX_PRIVATE_LIBS})
target_compile_options(xc_xbox PRIVATE ${XC_WARN_FLAGS})

if (XC_BUILD_HOST_TESTS)
    xc_add_host_test(test_xbox_protocol
        SOURCES
            tests/test_xbox_protocol.cpp
            ${CMAKE_SOURCE_DIR}/platforms/webos/adapters/evdev/gamepad_discovery.cpp
        INCLUDES
            ${CMAKE_SOURCE_DIR}/platforms
            ${CMAKE_SOURCE_DIR}/platforms/webos
        LIBS xc_xbox xc_core xc_test_fakes)

    xc_add_host_test(test_catalog
        SOURCES tests/test_catalog.cpp
        LIBS xc_core xc_xbox Threads::Threads)

    xc_add_host_test(test_auth
        SOURCES tests/test_auth.cpp
        LIBS xc_core xc_xbox xc_storage xc_test_fakes Threads::Threads)
endif ()
