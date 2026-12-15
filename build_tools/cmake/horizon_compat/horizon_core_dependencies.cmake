include_guard(GLOBAL)

# Horizon's own dependency modules discover Conan packages with find_package().
# In CoronaEngine those packages are in-tree third_party targets, so this
# compatibility module only publishes the stable Horizon alias names.
_horizon_require_target(quill::quill "in-tree third_party/quill")
_horizon_alias_target(horizon::fmt fmt::fmt)

if(HORIZON_BUILD_OCARINA)
    _horizon_alias_target(horizon::xxhash xxHash::xxhash)
endif()
