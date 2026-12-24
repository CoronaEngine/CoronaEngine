# Renderer dependencies are resolved by the parent project.
add_library(vision-ext INTERFACE)
target_link_libraries(vision-ext INTERFACE nlohmann_json::nlohmann_json)
