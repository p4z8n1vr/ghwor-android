# The guest source list is itself a codegen output, needed at configure time.
set(REXGLUE_HOST "${SDK}/out/linux-amd64/Release/rexglue" CACHE FILEPATH "Host ReXGlue CLI")
set(GHWOR_XEX "${ROOT}/assets/default.xex")
set(GHWOR_MANIFEST "${ROOT}/android/ghwor_manifest.toml")
set(GHWOR_GENERATED "${ROOT}/generated/android")
if(NOT EXISTS "${GHWOR_XEX}")
  message(FATAL_ERROR "GHWoR recompilation requires your own assets/default.xex (see assets/README.md)")
endif()
file(SHA256 "${GHWOR_XEX}" ghwor_sha256)
if(NOT ghwor_sha256 STREQUAL "609844c39ad575dd9532ad3898a7342aa1ec2f11fb4e9a2692d9de2e528cdefa")
  message(FATAL_ERROR "Unsupported default.xex build for the GHWoR function map (see assets/README.md)")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${REXGLUE_HOST}" "${GHWOR_XEX}" "${GHWOR_MANIFEST}"
  "${ROOT}/ghwor_analysis.toml" "${ROOT}/hooks/thread_waits.toml"
  "${ROOT}/ghwor_functions_auto.toml")
execute_process(
  COMMAND "${REXGLUE_HOST}" codegen "${GHWOR_MANIFEST}" --threads 2
  WORKING_DIRECTORY "${ROOT}"
  COMMAND_ERROR_IS_FATAL ANY)
include("${GHWOR_GENERATED}/sources.cmake")

# Each image defines xstart, kPPCImageConfig and its own rexguest section.
# Keep these local to libghwor so the homebrew in libmain stays independent.
add_library(ghwor SHARED ghwor_codegen_probe.cpp ghwor_title.cpp ghwor_waits.cpp ${GENERATED_SOURCES})
set_target_properties(ghwor PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(ghwor PRIVATE "${GHWOR_GENERATED}")
target_link_libraries(ghwor PRIVATE rex_android z)
include("${SDK}/cmake/rexglue_recomp_options.cmake")
rexglue_recomp_options(ghwor_options ghwor_optimized)
target_compile_options(ghwor PRIVATE ${ghwor_options})
target_precompile_headers(ghwor PRIVATE "${GHWOR_GENERATED}/ghwor_pch.h")
target_sources(main PRIVATE ghwor_android.cpp)
target_link_libraries(main PRIVATE ghwor)
target_compile_definitions(main PRIVATE GHWOR_RECOMP=1)
