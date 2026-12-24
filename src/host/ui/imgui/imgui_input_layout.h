#pragma once

#include <host/ui/input_router.h>
#include <imgui.h>

#include <span>
#include <vector>

namespace Corona::Systems::UI {

struct PanelItem {
    ImGuiID window;
    Panels::ViewId view;
    ImVec2 origin, size;
};

// Snapshot the displayed layout once platform windows have their SDL handles.
// The router keeps only value types and can dispatch before the next NewFrame.
std::vector<InputRegion> collect_input_regions(std::span<const PanelItem> items);

}  // namespace Corona::Systems::UI
