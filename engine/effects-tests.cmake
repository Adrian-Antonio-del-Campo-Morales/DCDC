# Independent effects verification, the 1,000-combination acceptance campaign and the
# simulation integration gate.
#
# Include this from engine/core.cmake (or the host build) after dcdc_core exists:
#
#     include("${CMAKE_CURRENT_SOURCE_DIR}/effects-tests.cmake")
#
# The executable is one translation unit: tests/effects_tests.cpp includes
# tests/synergy_campaign.cpp so both parts share the reference model and the production adapter
# without adding another header to the tree. The campaign file is listed as a source so edits
# rebuild the target, and marked HEADER_FILE_ONLY so CMake does not compile it twice.
include_guard(GLOBAL)

if (NOT TARGET dcdc_core)
    message(FATAL_ERROR "effects-tests.cmake requires dcdc_core; include it after the core library is defined")
endif()

set(DCDC_EFFECTS_TESTS_DIR "${CMAKE_CURRENT_LIST_DIR}/tests")

add_executable(dcdc_effects_tests
    "${DCDC_EFFECTS_TESTS_DIR}/effects_tests.cpp"
    "${DCDC_EFFECTS_TESTS_DIR}/synergy_campaign.cpp")
set_source_files_properties("${DCDC_EFFECTS_TESTS_DIR}/synergy_campaign.cpp"
    PROPERTIES HEADER_FILE_ONLY TRUE)
target_link_libraries(dcdc_effects_tests PRIVATE dcdc_core)
target_compile_features(dcdc_effects_tests PRIVATE cxx_std_17)
# The integration gate drives the real expedition through the internal arena factory declared in
# src/test_arena.hpp, which is test support and not part of the host boundary.
target_include_directories(dcdc_effects_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src")
# The real adapter in effects_tests.cpp translates every case onto
# resolve_effects(World&, const Hit&, const DamageBuild&) and compares the published outcome.
# The campaign switches from a reference-only checkpoint to required production acceptance and
# the --integration gate becomes executable. Remove this only if the production seam is removed.
target_compile_definitions(dcdc_effects_tests PRIVATE DCDC_EFFECTS_HAVE_PRODUCTION)
set_target_properties(dcdc_effects_tests PROPERTIES NO_SYSTEM_FROM_IMPORTED ON)
if (MSVC)
    target_compile_options(dcdc_effects_tests PRIVATE /W4)
else()
    target_compile_options(dcdc_effects_tests PRIVATE -Wall -Wextra)
endif()

# Three independent entries: the hand-calculated reference cases, the acceptance campaign and the
# simulation integration gate. They never overlap, so CTest does not resolve the campaign twice.
add_test(NAME dcdc_effects_hand COMMAND dcdc_effects_tests --hand)
set_tests_properties(dcdc_effects_hand PROPERTIES TIMEOUT 120
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

# Required-production acceptance: 1,000 deterministic distinct combinations, every one compared
# against the real resolver. It fails while the production adapter is disconnected and reports the
# missing production comparisons instead of passing reference-only output.
add_test(NAME dcdc_effects_campaign COMMAND dcdc_effects_tests --campaign)
set_tests_properties(dcdc_effects_campaign PROPERTIES TIMEOUT 120
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

# Simulation integration: boss defeat backlash killing the player resolves to a defeat, and the
# player's installed effect instances stay stable across a floor transition. Uses a temporary
# catalogue written into the build directory, never the shared data/ catalogue.
add_test(NAME dcdc_effects_integration COMMAND dcdc_effects_tests --integration)
# The gate creates and removes the relative directory dcdc_effects_integration_content, so it
# runs from the build directory instead of whatever directory invoked CTest.
set_tests_properties(dcdc_effects_integration PROPERTIES TIMEOUT 120
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
