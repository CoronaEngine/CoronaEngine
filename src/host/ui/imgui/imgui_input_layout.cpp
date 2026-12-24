#include "imgui_input_layout.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cstdint>

namespace Corona::Systems::UI {

namespace {
// Match ImGui::UpdateWindowManualResize. With zero window padding, resize
// targets overlap the image. Block them without shifting the panel origin.
void block_resize_handles(std::vector<InputRegion>& regions, const ImGuiWindow& window,
                          const ImGuiContext& context, SDL_WindowID id, SDL_FPoint origin) {
    const auto [left, top] = window.Pos;
    const auto [right, bottom] = window.Rect().Max;
    const float font = window.FontRefSize;
    const float draw = ImTrunc(ImMax(font * 1.35f, window.WindowRounding + 1.0f + font * 0.2f));
    const float grip = ImTrunc(draw * 0.75f);
    const float pad = context.WindowsBorderHoverPadding;
    auto block = [&](float x0, float y0, float x1, float y1) {
        regions.push_back({{}, id, {x0 - origin.x, y0 - origin.y, x1 - x0, y1 - y0}, origin});
    };
    block(right - grip, bottom - grip, right + pad, bottom + pad);
    if (!context.IO.ConfigWindowsResizeFromEdges) return;
    block(left - pad, bottom - grip, left + grip, bottom + pad);
    block(left - pad, top + grip, left + pad, bottom - grip);
    block(right - pad, top + grip, right + pad, bottom - grip);
    block(left + grip, top - pad, right - grip, top + pad);
    block(left + grip, bottom - pad, right - grip, bottom + pad);
}
}  // namespace

std::vector<InputRegion> collect_input_regions(std::span<const PanelItem> items) {
    std::vector<InputRegion> regions;
    const auto& context = *ImGui::GetCurrentContext();
    // Match ImGui's front-to-back window search. An image takes priority over
    // its own chrome, but never over a higher panel, menu or native popup.
    for (int i = context.Windows.Size - 1; i >= 0; --i) {
        const auto& window = *context.Windows[i];
        if (!window.Active || window.Hidden || (window.Flags & ImGuiWindowFlags_NoMouseInputs)) continue;
        const auto* viewport = window.Viewport;
        if (!viewport || !viewport->PlatformHandle) continue;
        const auto id = static_cast<SDL_WindowID>(reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle));
        const SDL_FPoint origin{viewport->Pos.x, viewport->Pos.y};
        const auto item = std::find_if(items.begin(), items.end(), [&](const PanelItem& panel) {
            return panel.window == window.ID;
        });
        const bool resizable = !(window.Flags & (ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize));
        if (item != items.end() && !window.Collapsed && item->view) {
            if (resizable && !window.DockIsActive && !(window.Flags & ImGuiWindowFlags_ChildWindow))
                block_resize_handles(regions, window, context, id, origin);
            regions.push_back({item->view, id, {item->origin.x - origin.x, item->origin.y - origin.y,
                                               item->size.x, item->size.y}, origin});
        }

        auto bounds = window.OuterRectClipped;
        if (bounds.IsInverted()) continue;
        if (resizable) bounds.Expand(context.WindowsBorderHoverPadding);
        InputRegion chrome{{}, id, {bounds.Min.x - origin.x, bounds.Min.y - origin.y,
                                    bounds.GetWidth(), bounds.GetHeight()}, origin};
        // PassthruCentralNode installs a hole on both the dockspace and its
        // parent. Copy each hole so the workspace remains reachable beneath.
        if (window.HitTestHoleSize.x > 0 && window.HitTestHoleSize.y > 0) {
            chrome.passthrough = {window.Pos.x + window.HitTestHoleOffset.x - origin.x,
                                  window.Pos.y + window.HitTestHoleOffset.y - origin.y,
                                  float(window.HitTestHoleSize.x), float(window.HitTestHoleSize.y)};
        }
        regions.push_back(chrome);
    }
    return regions;
}

}  // namespace Corona::Systems::UI
