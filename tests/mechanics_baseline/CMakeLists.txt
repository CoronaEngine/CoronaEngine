cmake_minimum_required(VERSION 4.0)
project(MechanicsBaseline LANGUAGES CXX)

# Run the same harness against separate worktrees and installed SDKs.
get_filename_component(default_engine "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(ENGINE_SOURCE_DIR "${default_engine}" CACHE PATH "CoronaEngine worktree under test")
set(ENGINE_DEPS_DIR "${ENGINE_SOURCE_DIR}/third_party" CACHE PATH "Initialized CoronaEngine third_party tree")
set(HORIZON_REVISION "" CACHE STRING "SDK commit if there is no adjacent package stamp")
find_package(Horizon CONFIG REQUIRED)
find_package(Git REQUIRED)
find_path(ENTT_HEADERS entt/entt.hpp PATHS "${ENGINE_DEPS_DIR}/entt/src" NO_DEFAULT_PATH REQUIRED)
find_path(JSON_HEADERS nlohmann/json.hpp PATHS "${ENGINE_DEPS_DIR}/nlohmann_json/single_include" NO_DEFAULT_PATH REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${ENGINE_SOURCE_DIR}" rev-parse HEAD
    OUTPUT_VARIABLE engine_head OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
set(stamp "${Horizon_DIR}/../../../../stamp.json")
if(EXISTS "${stamp}")
    file(READ "${stamp}" provenance)
    string(JSON sdk_head GET "${provenance}" source head)
    if(HORIZON_REVISION AND NOT sdk_head STREQUAL HORIZON_REVISION)
        message(FATAL_ERROR "Requested SDK revision does not match ${stamp}")
    endif()
elseif(HORIZON_REVISION)
    set(sdk_head "${HORIZON_REVISION}")
else()
    message(FATAL_ERROR "Pass -DHORIZON_REVISION=<SDK commit> for a manually installed SDK")
endif()

set(mechanics "${ENGINE_SOURCE_DIR}/src/systems/mechanics")
add_library(mechanics_pipelines OBJECT
    "${mechanics}/gpu_skinning.cpp" "${mechanics}/gpu_broadphase.cpp"
    "${mechanics}/gpu_rigid_integration.cpp" "${mechanics}/gpu_contact_solver.cpp"
    "${mechanics}/gpu_floor_sleep.cpp" "${mechanics}/gpu_collision.cpp")
target_compile_features(mechanics_pipelines PUBLIC cxx_std_20)
target_compile_definitions(mechanics_pipelines PUBLIC CORONA_ENABLE_HARDWARE ENTT_ID_TYPE=uint64_t
    ENTT_USE_ATOMIC NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_include_directories(mechanics_pipelines PUBLIC "${mechanics}"
    "${ENGINE_SOURCE_DIR}/include" "${ENGINE_SOURCE_DIR}/src" "${ENGINE_SOURCE_DIR}/src/vision"
    "${ENTT_HEADERS}" "${JSON_HEADERS}")
if(MSVC)
    target_compile_options(mechanics_pipelines PUBLIC /utf-8 /bigobj)
endif()
# This independent process has exactly one Horizon owner.
target_link_libraries(mechanics_pipelines PUBLIC Horizon::ocarina-native)
add_executable(mechanics_baseline main.cpp)
target_compile_definitions(mechanics_baseline PRIVATE ENGINE_HEAD="${engine_head}"
    HORIZON_HEAD="${sdk_head}" BUILD_CONFIG="$<CONFIG>")
target_link_libraries(mechanics_baseline PRIVATE mechanics_pipelines)
horizon_copy_runtime_dependencies(mechanics_baseline)
if(EXISTS "${mechanics}/precompile.cmake")
    include("${mechanics}/precompile.cmake")
    corona_embed_mechanics(mechanics_baseline mechanics_pipelines)
endif()
enable_testing()
add_test(NAME MechanicsBaseline COMMAND mechanics_baseline result.json)
add_test(NAME MechanicsExtended COMMAND mechanics_baseline extended.json --extended)
add_test(NAME MechanicsSteady COMMAND mechanics_baseline steady.json --steady)
set_tests_properties(MechanicsBaseline MechanicsExtended MechanicsSteady PROPERTIES
    TIMEOUT 300 RUN_SERIAL TRUE FAIL_REGULAR_EXPRESSION "Validation Error|VUID-")
