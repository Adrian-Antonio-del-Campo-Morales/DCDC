# Build description for the C++17 engine. This is the CMake source directory used by the
# editor settings and by engine/HOST.md.
#
# The core library, its native tests and their CTest entry live in engine/core.cmake and are
# included when that file is present. This file adds the host: the v1 wire codec, the
# libwebsockets endpoint, the fixed-step loop and the host checks.

cmake_minimum_required(VERSION 3.16)
project(dcdc_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# RFC 6455 is delegated to libwebsockets; JSON messages use nlohmann/json.
# The shipped libwebsockets config calls include_directories() at directory scope with an
# unresolved import prefix, which leaks bogus include paths into every target of this
# directory. Keep the directory clean around the call.
get_property(dcdc_directory_includes DIRECTORY PROPERTY INCLUDE_DIRECTORIES)
find_package(libwebsockets CONFIG REQUIRED)
set_property(DIRECTORY PROPERTY INCLUDE_DIRECTORIES ${dcdc_directory_includes})
find_package(Threads REQUIRED)

find_package(nlohmann_json CONFIG REQUIRED)
# Imported targets expose their include directories as system directories. One of them is
# the compiler's own include root, and GCC cannot resolve #include_next from -isystem for a
# directory it already searches by default (<cstdlib> then fails to find <stdlib.h>). The
# host targets below consume it as a plain -I instead, which is harmless.
set(DCDC_NO_SYSTEM_FROM_IMPORTED ON)

# The engine core: library, native tests and their CTest registration.
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/core.cmake")
    get_property(dcdc_directory_includes DIRECTORY PROPERTY INCLUDE_DIRECTORIES)
    include("${CMAKE_CURRENT_SOURCE_DIR}/core.cmake")
    set_property(DIRECTORY PROPERTY INCLUDE_DIRECTORIES ${dcdc_directory_includes})
endif()
if (TARGET dcdc_core)
    # The core links a header-only imported target; see the note above about -isystem.
    set_target_properties(dcdc_core PROPERTIES NO_SYSTEM_FROM_IMPORTED ${DCDC_NO_SYSTEM_FROM_IMPORTED})
endif()

# Host library: wire codec, WebSocket endpoint, sessions and the fixed-step loop.
add_library(dcdc_host_lib STATIC "${CMAKE_CURRENT_SOURCE_DIR}/src/connection.cpp")
target_include_directories(dcdc_host_lib
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(dcdc_host_lib PUBLIC websockets_shared Threads::Threads PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(dcdc_host_lib PROPERTIES NO_SYSTEM_FROM_IMPORTED ${DCDC_NO_SYSTEM_FROM_IMPORTED})
target_compile_features(dcdc_host_lib PUBLIC cxx_std_17)
if (MSVC)
    target_compile_options(dcdc_host_lib PRIVATE /W4)
else()
    target_compile_options(dcdc_host_lib PRIVATE -Wall -Wextra)
endif()

# Host checks: they drive the real loopback endpoint against an injected simulation double.
add_executable(dcdc_host_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/host_tests.cpp")
target_include_directories(dcdc_host_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(dcdc_host_tests PRIVATE dcdc_host_lib nlohmann_json::nlohmann_json)
set_target_properties(dcdc_host_tests PROPERTIES NO_SYSTEM_FROM_IMPORTED ${DCDC_NO_SYSTEM_FROM_IMPORTED})
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../contracts/first-slice.json" DCDC_FIXTURE_PATH)
target_compile_definitions(dcdc_host_tests PRIVATE "DCDC_FIXTURE_PATH=\"${DCDC_FIXTURE_PATH}\"")
# The expedition fixtures are the v2 wire contract shared with the browser agent.
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../contracts/expedition-v2.json" DCDC_EXPEDITION_FIXTURE_PATH)
target_compile_definitions(dcdc_host_tests PRIVATE
    "DCDC_EXPEDITION_FIXTURE_PATH=\"${DCDC_EXPEDITION_FIXTURE_PATH}\"")

add_test(NAME dcdc_host_tests COMMAND dcdc_host_tests)
set_tests_properties(dcdc_host_tests PROPERTIES TIMEOUT 120)

# The real executable needs the engine core for Simulation.
if (TARGET dcdc_core)
    add_executable(dcdc_host "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")
    target_link_libraries(dcdc_host PRIVATE dcdc_host_lib dcdc_core)
    set_target_properties(dcdc_host PROPERTIES NO_SYSTEM_FROM_IMPORTED ${DCDC_NO_SYSTEM_FROM_IMPORTED})

    # The host checks can also drive the same loopback route with the real engine and
    # catalogue, which is the native half of the integrated acceptance.
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../data" DCDC_DATA_DIR)
    target_link_libraries(dcdc_host_tests PRIVATE dcdc_core)
    target_compile_definitions(dcdc_host_tests PRIVATE
        DCDC_HAVE_CORE=1 "DCDC_DATA_DIR=\"${DCDC_DATA_DIR}\"")

    add_test(NAME dcdc_host_engine_tests
             COMMAND dcdc_host_tests --engine "${DCDC_DATA_DIR}")
    set_tests_properties(dcdc_host_engine_tests PROPERTIES TIMEOUT 120)

    # The expedition route against the real engine: selection, combat, weapon switch and the
    # state preserved across a reconnection.
    add_test(NAME dcdc_host_engine_expedition
             COMMAND dcdc_host_tests --engine-expedition "${DCDC_DATA_DIR}")
    set_tests_properties(dcdc_host_engine_expedition PROPERTIES TIMEOUT 180)

    # The final encounter through the real host and its SQLite restart, on a controlled
    # five-floor arena with a temporary profile. It begins with the fifth Warden one hit from
    # falling, so the transition and the durable reward are observed without a full expedition.
    add_test(NAME dcdc_host_engine_finale
             COMMAND dcdc_host_tests --engine-finale "${DCDC_DATA_DIR}")
    set_tests_properties(dcdc_host_engine_finale PROPERTIES TIMEOUT 120)

    # The captured v2 fixtures are checked by replaying them with this executable. Each run is two
    # live expeditions with retries, hence the generous timeout; a missing executable reports the
    # skip code the test declares instead of failing the suite.
    find_program(DCDC_NODE_EXECUTABLE NAMES node)
    if (DCDC_NODE_EXECUTABLE)
        add_test(NAME dcdc_host_capture
                 COMMAND "${DCDC_NODE_EXECUTABLE}"
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/capture-expedition.mjs"
                         --host "$<TARGET_FILE:dcdc_host>"
                         --content "${DCDC_DATA_DIR}")
        set_tests_properties(dcdc_host_capture PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
    else()
        message(STATUS "Node was not found; the dcdc_host_capture check is not registered")
    endif()
endif()
