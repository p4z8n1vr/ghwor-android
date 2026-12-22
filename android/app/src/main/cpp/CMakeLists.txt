cmake_minimum_required(VERSION 3.25)
project(ghwor_android_host LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)
set(SDK "${ROOT}/thirdparty/rexglue-sdk")
set(RUNTIME "${SDK}/out/android-arm64")

if(NOT ANDROID OR NOT ANDROID_ABI STREQUAL "arm64-v8a")
  message(FATAL_ERROR "This host requires Android ARM64")
endif()
add_library(main SHARED runtime_probe.cpp guest_probe.cpp synthetic_title_probe.cpp iso_diagnostic.cpp "${SDK}/cmake/rexglue_host_alloc_stub.cpp")
target_include_directories(main PRIVATE
  "${SDK}/include"
  "${SDK}/src" # private kernel test/control interfaces
  "${SDK}/tests/unit/gpu"
  "${SDK}/thirdparty" # PE fixture header
  "${SDK}/out/build/android-arm64/include"
  "${SDK}/thirdparty/sdl3/include"
  "${SDK}/thirdparty/Vulkan-Headers/include"
  "${SDK}/thirdparty/simde"
  "${SDK}/thirdparty/simde/simde"
  "${SDK}/thirdparty/spdlog/include"
  "${SDK}/thirdparty/tomlplusplus/include")
target_compile_definitions(main PRIVATE REX_PHYSICAL_OFFSET_IN_CODE=0)
target_compile_options(main PRIVATE -fno-char8_t -ffp-model=strict -Wall -Wextra)
target_link_directories(main PRIVATE "${RUNTIME}")
# Gradle stages the SDK libraries into jniLibs, so no duplicate imported targets.
target_link_libraries(main PRIVATE rexbase rexkernel rexppc SDL3 vulkan log android dl)

# Compiled by ReXGlue on the Linux host from an original PPC homebrew fixture.
set(HOMEBREW_GENERATED "${ROOT}/android/homebrew/work/generated")
if(NOT EXISTS "${HOMEBREW_GENERATED}/sources.cmake")
  message(FATAL_ERROR "Generate original PPC fixture first: python3 android/homebrew/generate.py")
endif()
include("${HOMEBREW_GENERATED}/sources.cmake")
target_sources(main PRIVATE homebrew_codegen_probe.cpp ${GENERATED_SOURCES})
target_include_directories(main PRIVATE "${HOMEBREW_GENERATED}")
