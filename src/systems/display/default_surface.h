#pragma once

// The default presentation surface. The engine keeps one global pointer: cameras created without
// an explicit surface inherit it. This is host/UI plumbing, not scene data, so it lives here
// instead of in the scene API.

#include <cstdint>
#include <systems/common/window/window_key.h>

namespace Corona {

// CPU-only host entry points. The scene consumes the published drawable size.
void publish_surface_extent(WindowKey window, std::uint32_t width, std::uint32_t height);
void clear_surface_extent(WindowKey window);

void set_default_surface(void* surface);
[[nodiscard]] void* get_default_surface();

}  // namespace Corona
