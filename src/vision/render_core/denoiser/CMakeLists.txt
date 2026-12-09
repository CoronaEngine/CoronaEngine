add_library(vision-denoiser INTERFACE)

add_subdirectory(SVGF)

# ReBLUR wraps NRD's CPU scheduler, whose bundled build is x86-64 only (it is
# compiled with SSE intrinsics; see scheduler/CMakeLists.txt). On other hosts the
# renderer builds the remaining denoisers instead of failing outright — plugins are
# loaded by name at runtime, so an absent one is a capability, not a link error.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" OR MSVC)
    add_subdirectory(ReBLUR)
else()
    message(STATUS "[Vision] Skipping ReBLUR denoiser: the bundled NRD CPU scheduler requires x86-64")
endif()

add_subdirectory(ReLAX)
add_subdirectory(SSAT)
