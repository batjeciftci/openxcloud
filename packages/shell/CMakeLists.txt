# Platform-agnostic TV shell application (packages/shell/src/).
if (XC_TARGET_WEBOS OR XC_TARGET_TIZEN OR XC_TARGET_ANDROID OR XC_TARGET_DESKTOP OR (XC_BUILD_HOST_TESTS AND XC_HAVE_SDL2 AND XC_HAVE_LIBDATACHANNEL))
    set(XC_SHELL_GOOGLE_CAST_SOURCES)
    if (XC_ENABLE_GOOGLE_CAST)
        set(XC_SHELL_GOOGLE_CAST_SOURCES src/app_google_cast.cpp)
    endif ()

    add_library(xc_shell STATIC
        src/tv_app_support.cpp
        src/app_companion.cpp
        ${XC_SHELL_GOOGLE_CAST_SOURCES}
        src/app_lifecycle.cpp
        src/app_event_loop.cpp
        src/app_gamepads.cpp
        src/app_worker_transitions.cpp
        src/app_input_actions.cpp
        src/app_pointer.cpp
        src/app_diagnostics_state.cpp
        src/app_diagnostics_capture.cpp
        src/app_artwork.cpp
        src/app_views.cpp
        src/app_navigation.cpp
        src/app_settings.cpp
        src/app_update.cpp
        src/app_pairing.cpp
        src/app_stream_launch.cpp
        src/app_accounts.cpp
        src/app_startup_cache.cpp
        src/app_home_loader.cpp
        src/app_stream.cpp
        src/app_draw.cpp)
    add_library(xc_tv_shell ALIAS xc_shell)
    target_include_directories(xc_shell PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(xc_shell PUBLIC
        xc_core xc_ui xc_xbox xc_webrtc xc_storage xc_companion)
    if (XC_ENABLE_GOOGLE_CAST)
        target_link_libraries(xc_shell PUBLIC xc_cast)
    endif ()
    target_compile_definitions(xc_shell PRIVATE XC_APP_VERSION="${XC_APP_VERSION}")
    if (XC_PREVIEW_BUILD)
        target_compile_definitions(xc_shell PRIVATE XC_PREVIEW_BUILD=1)
        if (XC_PREVIEW_LABEL)
            target_compile_definitions(xc_shell PRIVATE XC_PREVIEW_LABEL="${XC_PREVIEW_LABEL}")
        endif ()
    endif ()
    target_compile_options(xc_shell PRIVATE ${XC_WARN_FLAGS})
    if (XC_TARGET_WEBOS)
        target_compile_options(xc_shell PRIVATE -Os)
    endif ()
endif ()

if (XC_BUILD_HOST_TESTS)
    xc_add_host_test(test_application
        SOURCES tests/test_application.cpp
        INCLUDES
            ${CMAKE_SOURCE_DIR}/packages/cast/src
            ${CMAKE_SOURCE_DIR}/packages/shell/src
        LIBS xc_core xc_storage xc_i18n xc_test_fakes xc_json Threads::Threads)

    if (TARGET xc_shell AND NOT WIN32)
        xc_add_host_test(test_shell_accounts
            SOURCES tests/test_shell_accounts.cpp
            LIBS xc_shell xc_core xc_storage xc_xbox xc_ui xc_test_fakes Threads::Threads)
        set_tests_properties(test_shell_accounts PROPERTIES
            ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
    else ()
        message(STATUS "Skipping test_shell_accounts: requires non-Windows host SDL2 and libdatachannel")
    endif ()
endif ()
