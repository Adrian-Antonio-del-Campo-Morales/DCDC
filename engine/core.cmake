# Core simulation library and its native verification target.
#
# Included by the host build (engine/CMakeLists.txt) or by a temporary standalone
# driver. Source paths are absolute so this file can be included from any directory.

include_guard(GLOBAL)

set(DCDC_CORE_DIR "${CMAKE_CURRENT_LIST_DIR}")

# Header-only content dependency. Configure with -DCMAKE_PREFIX_PATH="C:/msys64/mingw64"
# so this resolves; see engine/CORE.md.
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Threads REQUIRED)
# Permanent progression is kept in SQLite; resolve it from the same prefix as the rest.
find_package(SQLite3 REQUIRED)

add_library(dcdc_core STATIC
    "${DCDC_CORE_DIR}/src/campaign.cpp"
    "${DCDC_CORE_DIR}/src/campaign_study.cpp"
    "${DCDC_CORE_DIR}/src/campaign_recording.cpp"
    "${DCDC_CORE_DIR}/src/combat.cpp"
    "${DCDC_CORE_DIR}/src/content.cpp"
    "${DCDC_CORE_DIR}/src/dungeon.cpp"
    "${DCDC_CORE_DIR}/src/effects.cpp"
    "${DCDC_CORE_DIR}/src/enemies.cpp"
    "${DCDC_CORE_DIR}/src/equipment.cpp"
    "${DCDC_CORE_DIR}/src/metaprogression.cpp"
    "${DCDC_CORE_DIR}/src/movement.cpp"
    "${DCDC_CORE_DIR}/src/projectiles.cpp"
    "${DCDC_CORE_DIR}/src/run.cpp"
    "${DCDC_CORE_DIR}/src/simulation.cpp"
    "${DCDC_CORE_DIR}/src/world.cpp")

target_include_directories(dcdc_core PUBLIC "${DCDC_CORE_DIR}/include")
target_compile_features(dcdc_core PUBLIC cxx_std_17)
target_link_libraries(dcdc_core PUBLIC SQLite::SQLite3 PRIVATE nlohmann_json::nlohmann_json Threads::Threads)
set_target_properties(dcdc_core PROPERTIES CXX_EXTENSIONS OFF)

enable_testing()

add_executable(dcdc_engine_tests "${DCDC_CORE_DIR}/tests/engine_tests.cpp")
# The internal arena factory lives in src/ and is only reachable from this test target.
target_include_directories(dcdc_engine_tests PRIVATE "${DCDC_CORE_DIR}/src")
# nlohmann/json is already the engine's content dependency: the replay control rewrites one
# catalogue roll_pool order in a scratch directory, so it parses the shipped file with it.
target_link_libraries(dcdc_engine_tests PRIVATE dcdc_core nlohmann_json::nlohmann_json)
# Imported targets expose their include directory as a system directory; GCC cannot resolve
# #include_next from -isystem for a directory it already searches by default. See
# engine/CMakeLists.txt for the same workaround on the host targets.
set_target_properties(dcdc_engine_tests PROPERTIES NO_SYSTEM_FROM_IMPORTED ON)

# The native suite reads the real catalogue, so invalid content is caught by CI too.
file(TO_CMAKE_PATH "${DCDC_CORE_DIR}/../data" DCDC_CORE_DATA_DIR)
target_compile_definitions(dcdc_engine_tests PRIVATE "DCDC_DATA_DIR=\"${DCDC_CORE_DATA_DIR}\"")

add_test(NAME dcdc_engine_tests COMMAND dcdc_engine_tests)
set_tests_properties(dcdc_engine_tests PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

# The permanent reward ledger: atomic grants, idempotent retries and persistence across reopen.
# Each check uses its own database file in the build directory.
add_executable(dcdc_metaprogression_tests "${DCDC_CORE_DIR}/tests/metaprogression_tests.cpp")
target_link_libraries(dcdc_metaprogression_tests PRIVATE dcdc_core)
set_target_properties(dcdc_metaprogression_tests PROPERTIES NO_SYSTEM_FROM_IMPORTED ON)
add_test(NAME dcdc_metaprogression_tests COMMAND dcdc_metaprogression_tests)
set_tests_properties(dcdc_metaprogression_tests PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

# Independent effects verification and the 1,000-combination synergy campaign. The file is
# authored by the test owner and included here after dcdc_core exists, so the root build keeps
# one integration point for the core library and every native suite.
if (EXISTS "${DCDC_CORE_DIR}/effects-tests.cmake")
    include("${DCDC_CORE_DIR}/effects-tests.cmake")
    # The effects suite drives the production Simulation through the internal arena factory in
    # src/test_arena.hpp, so it needs the same private include path as the other core suites.
    if (TARGET dcdc_effects_tests)
        target_include_directories(dcdc_effects_tests PRIVATE "${DCDC_CORE_DIR}/src")
    endif()
endif()

add_executable(dcdc_campaign_tests "${DCDC_CORE_DIR}/tests/campaign_tests.cpp")
target_link_libraries(dcdc_campaign_tests PRIVATE dcdc_core nlohmann_json::nlohmann_json)
set_target_properties(dcdc_campaign_tests PROPERTIES NO_SYSTEM_FROM_IMPORTED ON)
add_test(NAME dcdc_campaign_tests COMMAND dcdc_campaign_tests "${DCDC_CORE_DATA_DIR}")

add_executable(dcdc_lab "${DCDC_CORE_DIR}/tools/lab_cli.cpp")
target_link_libraries(dcdc_lab PRIVATE dcdc_core nlohmann_json::nlohmann_json)
target_compile_definitions(dcdc_lab PRIVATE "DCDC_DATA_DIR=\"${DCDC_CORE_DATA_DIR}\"")
set_target_properties(dcdc_lab PROPERTIES NO_SYSTEM_FROM_IMPORTED ON)
