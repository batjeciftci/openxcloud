# Tizen 5.5+ WebAssembly toolchain: Samsung Emscripten SDK 1.39.4.7 (fastcomp).
# Use with: cmake -DCMAKE_TOOLCHAIN_FILE=tizen/toolchain.cmake -DXC_TARGET_PLATFORM=tizen ...
if(NOT DEFINED ENV{EMSDK} OR "$ENV{EMSDK}" STREQUAL "")
    message(FATAL_ERROR "EMSDK is not set; run the Tizen build inside xc-tizen-build (Samsung Emscripten 1.39.4.7)")
endif()
set(EMSCRIPTEN_ROOT_PATH "$ENV{EMSDK}/fastcomp/emscripten" CACHE PATH "Samsung Emscripten root")
include("$ENV{EMSDK}/fastcomp/emscripten/cmake/Modules/Platform/Emscripten.cmake")
