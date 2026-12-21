# Consumer programs moved out of examples/: they exercise the public SDK and the
# CEF bridge from outside the engine. They build with the test family so
# `BUILD_CORONA_TESTING=ON` covers SDK consumers as well as the unit suite.
#
# `corona_add_host_program()` is shared with the CoronaEngine host (src/host/main.cpp)
# and provided by the project scope (build_tools/cmake/corona_add_host_program.cmake).

add_subdirectory(python_bridge)
add_subdirectory(sdk_scene)
add_subdirectory(shared_sdk_smoke)

# The bridge smoke needs the CEF-backed UI system; hosts that build without CEF
# skip it instead of failing on a target that cannot exist there.
if(TARGET corona_ui_system)
    add_subdirectory(bridge_smoke)
else()
    message(STATUS "[Corona:Tests] Skipping bridge_smoke (CEF UI system is not built)")
endif()
