#pragma once

namespace Corona::Panels {

// Logical content extent, native screen origin and the scale for each axis.
struct Geometry {
    int width, height;
    int screen_x, screen_y;
    float scale_x, scale_y;
    bool operator==(const Geometry&) const = default;
};

}  // namespace Corona::Panels
