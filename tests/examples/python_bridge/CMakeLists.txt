# C ABI bridge over the scene SDK.
#
# This is deliberately a shared library rather than a host executable:
# `corona_add_host_program()` builds executables, and the point here is a flat
# `extern "C"` surface that a non-C++ host (Python ctypes, C#, Rust, …) can bind
# to without a compiler.
#
# It lives under tests/examples/ with the other consumer programs: the C ABI
# surface is exercised by the test family's build, and the editor package's
# install script picks the produced DLL up from the tests build tree.

if(CORONA_SDK_SHARED)
    # The shared SDK already owns the one C ABI implementation. Do not embed a
    # second copy in the bridge: shared-build consumers load corona_sdk.dll.
    add_library(corona_python_bridge ALIAS corona_sdk)
    message(STATUS "[Corona:PythonBridge] shared SDK owns the C ABI; bridge target aliases corona_sdk")
    return()
endif()

add_library(corona_python_bridge SHARED python_bridge.cpp)

target_compile_features(corona_python_bridge PRIVATE cxx_std_20)

# The bridge links the scene SDK and the C ABI implementation object library;
# the engine stays a private dependency, so a host links nothing but this DLL.
target_link_libraries(corona_python_bridge PRIVATE corona::sdk)
target_sources(corona_python_bridge PRIVATE $<TARGET_OBJECTS:corona_c_api_objects>)

# Symbols are exported one by one with ABI_API rather than through
# WINDOWS_EXPORT_ALL_SYMBOLS: the engine's static libraries drag in thousands of
# C++ template instantiations, and exporting those would both bloat the export
# table and expose internals that are not a contract.
set_target_properties(corona_python_bridge PROPERTIES
    OUTPUT_NAME "corona_python_bridge"
    WINDOWS_EXPORT_ALL_SYMBOLS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

message(STATUS "[Corona:PythonBridge] C ABI bridge over the scene SDK configured")
