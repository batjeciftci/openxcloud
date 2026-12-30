cmake_minimum_required(VERSION 3.16)
project(openxcloud C CXX)

if (NOT DEFINED XC_BUILD_HOST_TESTS AND NOT CMAKE_CROSSCOMPILING AND NOT EMSCRIPTEN AND NOT ANDROID)
    set(XC_BUILD_HOST_TESTS ON CACHE BOOL "Build and register CTest host unit test suites")
endif ()

if (XC_BUILD_HOST_TESTS)
    include(CTest)
endif ()

add_subdirectory(native-app)
