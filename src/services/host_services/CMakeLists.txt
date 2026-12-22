add_library(corona_host_services STATIC
    host_commands.cpp
    host_commands.h
    input_queue.cpp
    input_queue.h
    signal_mailbox.h
)

add_library(corona::host_services ALIAS corona_host_services)

target_include_directories(corona_host_services
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>
)

target_compile_features(corona_host_services PUBLIC cxx_std_20)

target_link_libraries(corona_host_services PUBLIC nlohmann_json::nlohmann_json)
