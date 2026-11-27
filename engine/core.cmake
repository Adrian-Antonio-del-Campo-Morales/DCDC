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

add_library(dcdc_core STATIC
    "${DCDC_CORE_DIR}/src/content.cpp"
    "${DCDC_CORE_DIR}/src/dungeon.cpp"
    "${DCDC_CORE_DIR}/src/equipment.cpp"
    "${DCDC_CORE_DIR}/src/movement.cpp"
    "${DCDC_CORE_DIR}/src/run.cpp"
    "${DCDC_CORE_DIR}/src/simulation.cpp"
    "${DCDC_CORE_DIR}/src/world.cpp")

target_include_directories(dcdc_core PUBLIC "${DCDC_CORE_DIR}/include")
target_compile_features(dcdc_core PUBLIC cxx_std_17)
target_link_libraries(dcdc_core PRIVATE nlohmann_json::nlohmann_json Threads::Threads)
set_target_properties(dcdc_core PROPERTIES CXX_EXTENSIONS OFF)

enable_testing()

add_executable(dcdc_engine_tests "${DCDC_CORE_DIR}/tests/engine_tests.cpp")
# The internal arena factory lives in src/ and is only reachable from this test target.
target_include_directories(dcdc_engine_tests PRIVATE "${DCDC_CORE_DIR}/src")
target_link_libraries(dcdc_engine_tests PRIVATE dcdc_core)

# The native suite reads the real catalogue, so invalid content is caught by CI too.
file(TO_CMAKE_PATH "${DCDC_CORE_DIR}/../data" DCDC_CORE_DATA_DIR)
target_compile_definitions(dcdc_engine_tests PRIVATE "DCDC_DATA_DIR=\"${DCDC_CORE_DATA_DIR}\"")

add_test(NAME dcdc_engine_tests COMMAND dcdc_engine_tests)
set_tests_properties(dcdc_engine_tests PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
