#pragma once

#include <host/panels/panel_geometry.h>
#include <host/ui/input_router.h>

#include <optional>
#include <systems/common/window/window_events.h>

namespace Corona::Systems::UI {

// SDL inputs use logical client coordinates. The HTML screen origin and
// camera target also need native screen coordinates and physical pixels.
struct SdlWindowGeometry {
    SDL_WindowID id{};
    SDL_Point origin{};
    SDL_Point screen_origin{};
    SDL_Point logical{};
    SDL_Point pixels{};
    bool visible{};

    [[nodiscard]] WindowGeometry snapshot() const {
        return {logical.x, logical.y, pixels.x, pixels.y, screen_origin.x, screen_origin.y, visible};
    }
    [[nodiscard]] bool drawable() const;
    [[nodiscard]] Panels::Geometry content_geometry(SDL_FRect bounds) const;
    [[nodiscard]] Panels::Geometry workspace_geometry() const;
    [[nodiscard]] std::optional<InputRegion> workspace_region(Panels::ViewId view) const;
};

[[nodiscard]] SdlWindowGeometry read_window_geometry(SDL_Window* window);

}  // namespace Corona::Systems::UI
