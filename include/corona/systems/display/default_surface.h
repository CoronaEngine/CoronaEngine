#pragma once

// The default presentation surface. The engine keeps one global pointer: cameras created without
// an explicit surface inherit it. This is host/UI plumbing, not scene data, so it lives here
// instead of in the scene API.

namespace Corona {

void set_default_surface(void* surface);
[[nodiscard]] void* get_default_surface();

}  // namespace Corona
