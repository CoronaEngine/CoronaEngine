# Compatibility package config for the in-tree third_party/tinybvh.
if(NOT TARGET tinybvh::tinybvh)
    message(FATAL_ERROR "[3rdparty] tinybvh::tinybvh must be created before tinybvh is found")
endif()
set(tinybvh_VERSION "1.9.2")
