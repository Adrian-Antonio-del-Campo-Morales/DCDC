# Standalone tick-benchmark target.
#
# This file is independent of engine/CMakeLists.txt: include it from a small driver project and
# it brings in the core library, then adds only the benchmark executable. The eventual owner of
# the core build can integrate it by including this file after core.cmake, or by copying the
# target definition.
#
# Driver snippet (paths adjusted to the checkout or snapshot under test):
#
#   cmake_minimum_required(VERSION 3.16)
#   project(dcdc_tick_benchmark_driver LANGUAGES CXX)
#   set(CMAKE_CXX_STANDARD 17)
#   set(CMAKE_CXX_STANDARD_REQUIRED ON)
#   if (NOT CMAKE_BUILD_TYPE)
#       set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
#   endif()
#   include("<checkout>/engine/tools/benchmark.cmake")
#
# Configure with -DCMAKE_PREFIX_PATH="C:/msys64/mingw64" and build the
# `dcdc_tick_benchmark` target. No host or browser dependency is needed.

include_guard(GLOBAL)

# core.cmake defines dcdc_core, its tests and DCDC_CORE_DIR. Include it when the including
# project has not already done so.
if (NOT TARGET dcdc_core)
    if (EXISTS "${CMAKE_CURRENT_LIST_DIR}/../core.cmake")
        include("${CMAKE_CURRENT_LIST_DIR}/../core.cmake")
    else()
        message(FATAL_ERROR "benchmark.cmake: include engine/core.cmake before this file")
    endif()
endif()

# The harness reads the internal arena factory from engine/src, like the native test target.
set(DCDC_BENCHMARK_ENGINE_DIR "${CMAKE_CURRENT_LIST_DIR}/..")

add_executable(dcdc_tick_benchmark "${CMAKE_CURRENT_LIST_DIR}/tick-benchmark.cpp")
target_include_directories(dcdc_tick_benchmark PRIVATE "${DCDC_BENCHMARK_ENGINE_DIR}/src")
target_link_libraries(dcdc_tick_benchmark PRIVATE dcdc_core nlohmann_json::nlohmann_json)
target_compile_features(dcdc_tick_benchmark PRIVATE cxx_std_17)
set_target_properties(dcdc_tick_benchmark PROPERTIES
    CXX_EXTENSIONS OFF
    # GCC cannot resolve #include_next from -isystem for a directory it already searches by
    # default; the imported nlohmann target must be consumed as a plain -I.
    NO_SYSTEM_FROM_IMPORTED ON)

file(TO_CMAKE_PATH "${DCDC_BENCHMARK_ENGINE_DIR}/../data" DCDC_BENCHMARK_DEFAULT_CONTENT)
file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/benchmark-results" DCDC_BENCHMARK_DEFAULT_OUTPUT)
target_compile_definitions(dcdc_tick_benchmark PRIVATE
    "DCDC_BENCHMARK_DEFAULT_CONTENT=\"${DCDC_BENCHMARK_DEFAULT_CONTENT}\""
    "DCDC_BENCHMARK_DEFAULT_OUTPUT=\"${DCDC_BENCHMARK_DEFAULT_OUTPUT}\""
    "DCDC_BENCHMARK_BUILD_TYPE=\"${CMAKE_BUILD_TYPE}\""
    "DCDC_BENCHMARK_COMPILER=\"${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\"")

if (MSVC)
    target_compile_options(dcdc_tick_benchmark PRIVATE /W4)
else()
    target_compile_options(dcdc_tick_benchmark PRIVATE -Wall -Wextra)
endif()
