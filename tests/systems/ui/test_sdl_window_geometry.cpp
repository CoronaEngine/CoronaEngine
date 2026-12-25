#include <host/ui/sdl/sdl_window_geometry.h>
#include <stdexcept>

int main() {
    using namespace Corona;
    using Systems::UI::map_pointer;
    const WindowGeometry left{800, 600, 1600, 900, -1600, 120, true};
    const WindowGeometry right{800, 600, 1000, 750, 0, 0, true};
    if (!left.drawable() || left.scale_x() != 2.f || left.scale_y() != 1.5f ||
        right.scale_x() != 1.25f || right.scale_y() != 1.25f)
        throw std::runtime_error("logical and physical sizes conflated");
    const auto point = map_pointer({40.f, 120.f}, right, left);
    if (point.x != 825.f || point.y != 20.f) throw std::runtime_error("wrong cross-window pointer conversion");
    const auto back = map_pointer(point, left, right);
    if (back.x != 40.f || back.y != 120.f) throw std::runtime_error("lost precision on pointer round trip");
    auto minimized = right;
    minimized.visible = false;
    if (minimized.drawable() || WindowGeometry{}.drawable() || WindowGeometry{}.scale_x() != 0 ||
        Systems::UI::read_window_geometry(nullptr).drawable())
        throw std::runtime_error("empty surface reported drawable");
}
