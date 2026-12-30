# File persistence, POSIX clock/log primitives, Tizen-safe 64-bit atomics, and local diagnostics.
add_library(xc_platform_primitives INTERFACE)
target_include_directories(xc_platform_primitives INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src/platform)

add_library(xc_storage STATIC
    src/account_roster_store.cpp
    src/atomic_file.cpp
    src/favorites_store.cpp
    src/file_storage.cpp
    src/settings_store.cpp
    src/startup_cache_store.cpp
    src/diagnostics_local.cpp
    src/diagnostics_protocol.cpp
    src/diagnostics_ring.cpp)
add_library(xc_diagnostics ALIAS xc_storage)
target_include_directories(xc_storage PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xc_storage
    PUBLIC xc_core xc_platform_primitives
    PRIVATE xc_json Threads::Threads)
target_compile_options(xc_storage PRIVATE ${XC_WARN_FLAGS})

if (XC_BUILD_HOST_TESTS)
    xc_add_host_test(test_favorites
        SOURCES tests/test_favorites.cpp
        LIBS xc_core xc_storage xc_test_fakes xc_json)

    xc_add_host_test(test_account_roster
        SOURCES tests/test_account_roster.cpp
        LIBS xc_core xc_storage xc_test_fakes xc_json)

    xc_add_host_test(test_diagnostics
        SOURCES tests/test_diagnostics.cpp
        LIBS xc_core xc_storage Threads::Threads)

    xc_add_host_test(test_log_queue
        SOURCES tests/test_log_queue.cpp
        LIBS xc_core xc_storage Threads::Threads)
endif ()
