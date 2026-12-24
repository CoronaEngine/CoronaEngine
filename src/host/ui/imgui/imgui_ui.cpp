#include <horizon/core/logging.h>
#include <host/ui/ui_frame_runner.h>
#include <host/ui/vulk/vulkan_backend.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/camera_viewport_manager.h>
#include <core/shared_data_hub.h>
#include "imgui_platform.h"
#include "imgui_workspace.h"
#include "imgui_input_layout.h"
#include <host/ui/panel_manager.h>
#include <imgui.h>
#include <imgui_internal.h> // DockBuilder default layout; pinned with the core library.
#include <backends/imgui_impl_sdl3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace Corona::Systems::UI {
namespace {
struct ContentRect {
    int tab_id;
    ImGuiID viewport, window;
    ImVec2 origin, size;
};
std::string window_name(const UiPanel& tab) {
    if (tab.main_workspace) return kMainWorkspaceName;
    return tab.panel_title + "###Corona.Panel." +
        (tab.panel_id.empty() ? std::to_string(tab.tab_id) : tab.panel_id);
}
// A camera view renders at the host window's physical pixels, capped with the
// same 1080p-area policy the main viewport applies on the Web side. The display
// rect stays full-size, so a capped frame is upscaled rather than cropped.
constexpr int kMaxCameraViewRenderPixels = 1920 * 1080;
void cap_camera_view_render_extent(int& width, int& height) {
    if (width <= 0 || height <= 0) return;
    const auto pixels = static_cast<std::int64_t>(width) * static_cast<std::int64_t>(height);
    if (pixels <= kMaxCameraViewRenderPixels) return;
    const double ratio = std::sqrt(static_cast<double>(kMaxCameraViewRenderPixels) /
                                   static_cast<double>(pixels));
    width = std::max(1, static_cast<int>(std::lround(static_cast<double>(width) * ratio)));
    height = std::max(1, static_cast<int>(std::lround(static_cast<double>(height) * ratio)));
}

}  // namespace

void UiFrameRunner::render_frame(UiFrameContext& context, bool game_ui) {
    auto& manager = *context.panels;
    retry_imgui_platform_retirement();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    auto* main_viewport = ImGui::GetMainViewport();
    dockspace_ = ImGui::GetID("Corona.Editor.Dockspace");
    if (!ImGui::DockBuilderGetNode(dockspace_)) {
        // The first-run skeleton: side and bottom zones the user can drop panels into.
        // Which panel lands where is the user's layout, remembered by ImGui.
        ImGui::DockBuilderAddNode(dockspace_, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(
            dockspace_, ImVec2(main_viewport->WorkSize.x,
                               main_viewport->WorkSize.y - 66.0f - 24.0f));
        auto center = dockspace_;
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.22f, nullptr, &center);
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.28f, nullptr, &center);
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.28f, nullptr, &center);
        ImGui::DockBuilderFinish(dockspace_);
    }
    draw_editor_dockspace(dockspace_, main_viewport);
    std::vector<ContentRect> contents;
    Panels::ViewId main_view{}, requested_focus{};
    for (auto& [tab_id, panel] : manager.panels()) {
        auto* tab = &panel;
        if (!tab->open) continue;
        const bool main = tab->main_workspace;
        const auto name = window_name(*tab);
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoScrollWithMouse;
        if (tab->camera_view) {
            // Display currently owns one optics layer per native surface. Match the old
            // implementation: camera windows cannot merge into another surface.
            flags |= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground;
        }
        ImGuiWindowClass window_class;
        if (tab->camera_view) window_class.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
        ImGui::SetNextWindowClass(&window_class);
        if (!main && !tab->camera_view) {
            // Panels open below the workspace top/project bars and are dockable by dragging.
            ImGui::SetNextWindowPos(
                ImVec2(main_viewport->Pos.x + static_cast<float>(tab->initial_x),
                       main_viewport->Pos.y + static_cast<float>(tab->initial_y)),
                ImGuiCond_FirstUseEver);
        }
        if (!main && !tab->laid_out) {
            ImGui::SetNextWindowSize(ImVec2(static_cast<float>(std::max(tab->geometry.width, 320)),
                static_cast<float>(std::max(tab->geometry.height, 240))), ImGuiCond_FirstUseEver);
            if (tab->camera_view) {
                // A camera surface always opens in its own window at the rect the camera saved.
                ImGui::SetNextWindowDockID(0);
                ImGui::SetNextWindowPos(ImVec2(main_viewport->Pos.x + tab->initial_x,
                    main_viewport->Pos.y + tab->initial_y), ImGuiCond_FirstUseEver);
            }
            // Everything else stays wherever ImGui put it: a new window opens floating and
            // the layout saved in imgui.ini is what keeps it there.
            tab->laid_out = true;
        }
        bool open = true;
        bool visible;
        if (!main && tab->native_focus_requested) {
            ImGui::SetNextWindowFocus();
            requested_focus = tab->view;
            tab->native_focus_requested = false;
        }
        if (main) {
            visible = begin_main_workspace();
        } else {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            visible = ImGui::Begin(name.c_str(), &open, flags);
        }
        const auto origin = ImGui::GetCursorScreenPos();
        auto size = ImGui::GetContentRegionAvail();
        const bool usable = open && visible && size.x > 0 && size.y > 0;
        manager.set_visible(*tab, usable);
        if (usable) {
            const int width = std::max(1, static_cast<int>(size.x));
            const int height = std::max(1, static_cast<int>(size.y));
            manager.update_texture(*tab, width, height);
            if (is_valid_texture_id(tab->texture_id)) ImGui::Image(tab->texture_id, size);
            else ImGui::Dummy(size);
            contents.push_back({tab_id, ImGui::GetWindowViewport()->ID, ImGui::GetCurrentWindowRead()->ID,
                                origin, size});
            if (main) main_view = tab->view;
        }
        if (main) end_main_workspace();
        else {
            ImGui::End();
            ImGui::PopStyleVar();
        }
        if (!open) tab->open = false;
    }

    ImGui::Render();
    ImGui::UpdatePlatformWindows();
    // Platform handles become available here, including a viewport created this frame.
    std::vector<PanelItem> items;
    items.reserve(contents.size());
    for (const auto& content : contents) {
        auto* tab = manager.get_tab(content.tab_id);
        auto* viewport = ImGui::FindViewportByID(content.viewport);
        if (!tab || !viewport || !viewport->PlatformHandle) continue;
        const auto id = static_cast<SDL_WindowID>(reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle));
        auto* window = SDL_GetWindowFromID(id);
        if (!window) continue;
        const auto surface = native_surface_from_sdl_window(window);
        int logical_w = 1, logical_h = 1, pixel_w = 1, pixel_h = 1;
        SDL_GetWindowSize(window, &logical_w, &logical_h);
        SDL_GetWindowSizeInPixels(window, &pixel_w, &pixel_h);
        const float sx = static_cast<float>(pixel_w) / std::max(1, logical_w);
        const float sy = static_cast<float>(pixel_h) / std::max(1, logical_h);
        const int x = static_cast<int>((content.origin.x - viewport->Pos.x) * sx);
        const int y = static_cast<int>((content.origin.y - viewport->Pos.y) * sy);
        int screen_x = static_cast<int>(content.origin.x), screen_y = static_cast<int>(content.origin.y);
#ifdef _WIN32
        POINT point{x, y};
        ClientToScreen(static_cast<HWND>(surface), &point);
        screen_x = point.x; screen_y = point.y;
#endif
        // Queue a single complete geometry before accepting SDL coordinates
        // from this layout. A rejected resize must not activate a stale hit area.
        const int width = std::max(1, static_cast<int>(content.size.x));
        const int height = std::max(1, static_cast<int>(content.size.y));
        if (tab->visible && manager.set_geometry(*tab, {width, height, screen_x, screen_y, sx, sy}))
            items.push_back({content.window, tab->view, content.origin, content.size});
        if (tab->camera_view) {
            // The native camera frame follows the window's physical pixels. The
            // Web side no longer owns this size: it only resizes the window.
            const int pixel_width = std::max(1, static_cast<int>(std::lround(content.size.x * sx)));
            const int pixel_height = std::max(1, static_cast<int>(std::lround(content.size.y * sy)));
            int render_width = pixel_width, render_height = pixel_height;
            cap_camera_view_render_extent(render_width, render_height);
            CameraViewportManager::instance().bind_surface(content.tab_id, surface, x, y, render_width, render_height);
            CameraViewportManager::instance().update_layout(content.tab_id, x, y, pixel_width, pixel_height);
        }
        if (tab->web_camera_handle && tab->web_camera_width > 0) {
            // The DOM rectangle is also the picking coordinate boundary.
            // Use it for the main view too, rather than stretching its image
            // across a different native-window rectangle.
            Corona::CameraStateUpdateCommand command{};
            command.camera_handle = tab->web_camera_handle;
            command.fields = Corona::CameraStateUpdateField::Viewport;
            command.surface = surface;
            command.view_open = false;
            command.view_x = x + static_cast<int>(tab->web_camera_x * sx);
            command.view_y = y + static_cast<int>(tab->web_camera_y * sy);
            command.view_width = std::max(1, static_cast<int>(tab->web_camera_width * sx));
            command.view_height = std::max(1, static_cast<int>(tab->web_camera_height * sy));
            command.render_width = std::max(1, static_cast<int>(tab->web_camera_render_width * sx));
            command.render_height = std::max(1, static_cast<int>(tab->web_camera_render_height * sy));
            command.authority = tab->web_camera_authority;
            SharedDataHub::instance().enqueue_camera_state_update(std::move(command));
        }
    }
    auto& input = manager.input();
    input.set_layout(collect_input_regions(items));
    if (requested_focus) input.focus(requested_focus);
    if (game_ui && !input.focused() && SDL_GetKeyboardFocus() == context.window) input.focus(main_view);
    render_imgui_platform_windows(*context.vulkan_backend);
    for (auto it = manager.panels().begin(); it != manager.panels().end();) {
        const auto& [tab_id, panel] = *it++;
        if (panel.open) continue;
        manager.remove_tab(tab_id);
    }
}
}
