# Desktop/host CLI protocol test client.
if (XC_HAVE_LIBDATACHANNEL AND XC_HAVE_CURL AND XC_HAVE_OPUS)
    add_executable(xcloud-native-host main_host.cpp)
    target_link_libraries(xcloud-native-host PRIVATE xc_shared xc_core Threads::Threads)
    target_compile_options(xcloud-native-host PRIVATE ${XC_WARN_FLAGS})
endif ()
