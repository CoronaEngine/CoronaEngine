#pragma once

#include <cstddef>

namespace Corona::Systems::UI {

// Shared vertex binding for textured quads and translated ImGui vertices.
struct DrawVertex {
    float pos[2];
    float uv[2];
    float color[4];
};
static_assert(sizeof(DrawVertex) == 32 && offsetof(DrawVertex, pos) == 0 &&
              offsetof(DrawVertex, uv) == 8 && offsetof(DrawVertex, color) == 16);

}  // namespace Corona::Systems::UI
