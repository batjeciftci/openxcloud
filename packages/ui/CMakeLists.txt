# SDL2 UI screens/renderer, i18n, artwork cache, boot chime, and controller/virtual input adapters.
add_library(xc_input STATIC
    src/composite_gamepad_port.cpp
    src/controller_input_router.cpp
    src/virtual_input.cpp)
target_include_directories(xc_input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xc_input PUBLIC xc_core PRIVATE Threads::Threads)
target_compile_options(xc_input PRIVATE ${XC_WARN_FLAGS})

add_library(xc_i18n STATIC src/i18n.cpp)
target_include_directories(xc_i18n PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xc_i18n PUBLIC xc_core)
target_compile_options(xc_i18n PRIVATE ${XC_WARN_FLAGS})

add_library(xc_artwork STATIC src/artwork.cpp)
target_include_directories(xc_artwork PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xc_artwork PUBLIC xc_core PRIVATE xc_json Threads::Threads)
target_compile_options(xc_artwork PRIVATE ${XC_WARN_FLAGS})

if (XC_TARGET_WEBOS)
    set_property(SOURCE src/composite_gamepad_port.cpp src/i18n.cpp APPEND PROPERTY COMPILE_OPTIONS "-Os")
endif ()

if (XC_TARGET_WEBOS OR XC_TARGET_TIZEN OR XC_TARGET_ANDROID OR XC_TARGET_DESKTOP OR (XC_BUILD_HOST_TESTS AND XC_HAVE_SDL2))
    set(XC_UI_CXX_SOURCES
        src/brand_logo_data.cpp
        src/fluent_icons_data.cpp
        src/screens.cpp
        src/screens_boot.cpp
        src/screens_shell.cpp
        src/screens_home.cpp
        src/screens_detail.cpp
        src/screens_library.cpp
        src/screens_consoles.cpp
        src/screens_settings.cpp
        src/screens_pairing.cpp
        src/screens_overlays.cpp
        src/screens_companion.cpp
        src/screens_signin.cpp
        src/ui.cpp)

    add_library(xc_ui STATIC
        ${XC_UI_CXX_SOURCES}
        ${TP}/qrcodegen/c/qrcodegen.c)
    add_library(xc_ui_sdl ALIAS xc_ui)
    target_include_directories(xc_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_include_directories(xc_ui SYSTEM PRIVATE ${TP}/stb ${TP}/qrcodegen/c)
    target_compile_definitions(xc_ui PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
    if (XC_PREVIEW_BUILD)
        target_compile_definitions(xc_ui PRIVATE XC_PREVIEW_BUILD=1)
        if (XC_PREVIEW_LABEL)
            target_compile_definitions(xc_ui PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
        endif ()
    endif ()
    target_link_libraries(xc_ui PUBLIC SDL2 xc_core xc_input xc_i18n xc_artwork)
    set_source_files_properties(${XC_UI_CXX_SOURCES} PROPERTIES COMPILE_OPTIONS "${XC_WARN_FLAGS}")

    if (XC_TARGET_WEBOS)
        set_property(SOURCE
            src/screens.cpp
            src/screens_boot.cpp
            src/screens_shell.cpp
            src/screens_home.cpp
            src/screens_detail.cpp
            src/screens_library.cpp
            src/screens_consoles.cpp
            src/screens_settings.cpp
            src/screens_pairing.cpp
            src/screens_overlays.cpp
            src/screens_companion.cpp
            src/screens_signin.cpp
            APPEND PROPERTY COMPILE_OPTIONS "-Os")
    endif ()
endif ()

if (XC_BUILD_HOST_TESTS)
    xc_add_host_test(test_ui_shape
        SOURCES tests/test_ui_shape.cpp
        INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src
        SYSTEM_INCLUDES ${TP}/stb
        LIBS xc_core)

    xc_add_host_test(test_ui_cache
        SOURCES tests/test_ui_cache.cpp
        INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src
        LIBS xc_core)

    xc_add_host_test(test_input
        SOURCES
            tests/test_input.cpp
            ${CMAKE_SOURCE_DIR}/platforms/webos/adapters/evdev/evdev_mapping.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/platforms/webos
        LIBS xc_core xc_input xc_webrtc_core xc_xbox Threads::Threads)

    # Cross-package storage/xbox tests that link headless UI units (xc_artwork / xc_i18n).
    xc_add_host_test(test_startup_cache
        SOURCES ${CMAKE_SOURCE_DIR}/packages/storage/tests/test_startup_cache.cpp
        LIBS xc_core xc_storage xc_artwork xc_test_fakes xc_json Threads::Threads)

    xc_add_host_test(test_update_check
        SOURCES ${CMAKE_SOURCE_DIR}/packages/xbox/tests/test_update_check.cpp
        LIBS xc_core xc_xbox xc_storage xc_i18n)
endif ()
