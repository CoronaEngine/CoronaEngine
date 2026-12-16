vision_add_builtin_nodes(
    TARGET vision-filter-builtins
    CATEGORY filter
    HOST vision-base
    SOURCES impl.cpp
    REGISTRY filter_registry.cpp)
