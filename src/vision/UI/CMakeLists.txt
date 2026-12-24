file(GLOB_RECURSE HEADER_FILES *.h*)
file(GLOB_RECURSE SOURCE_FILES *.c*)

# Keep the renderer's abstract widget and window contracts in one library.
# Native windows and presentation are owned by the engine host and Display.
add_library(vision-UI SHARED ${SOURCE_FILES}
        ../window/GUI/window.cpp
        ../window/GUI/widgets.cpp)
if(WIN32)
    target_link_libraries(vision-UI PRIVATE ole32 shell32)
endif()
target_link_libraries(vision-UI PUBLIC
        vision-math
        Horizon::ocarina-include
        corona-gpu-runtime)

set_target_properties(vision-UI PROPERTIES
        PUBLIC_HEADER "${HEADER_FILES}"
        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
        WINDOWS_EXPORT_ALL_SYMBOLS ON)