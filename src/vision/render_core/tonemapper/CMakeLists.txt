vision_add_builtin_nodes(
    TARGET vision-tonemapper-builtins
    CATEGORY tonemapper
    HOST vision-base
    SOURCES impl.cpp
    REGISTRY tonemapper_registry.cpp)
