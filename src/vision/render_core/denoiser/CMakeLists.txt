add_library(vision-denoiser INTERFACE)

# Keep ReBLUR on the platforms validated for the CPU scheduler.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" OR MSVC)
    add_subdirectory(ReBLUR)
else()
    message(STATUS "[Vision] Skipping ReBLUR denoiser: CPU scheduler has only been validated on x86-64")
endif()

add_subdirectory(ReLAX)
add_subdirectory(SSAT)
