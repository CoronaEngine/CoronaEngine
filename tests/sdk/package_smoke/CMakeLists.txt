cmake_minimum_required(VERSION 3.24)
project(corona_sdk_c_consumer LANGUAGES C)

find_package(corona-sdk CONFIG REQUIRED)

add_executable(corona_sdk_c_consumer main.c)
target_link_libraries(corona_sdk_c_consumer PRIVATE corona::sdk)
