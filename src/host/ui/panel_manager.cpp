#include "panel_manager.h"

#include <host/ui/camera_viewport_manager.h>
#include <horizon/core/logging.h>

#include <algorithm>

namespace Corona::Systems::UI {
namespace {
std::string panel_title(const std::string& kind) {
    if (kind == "outliner") return "场景树";
    if (kind == "camera") return "相机";
    if (kind == "audio") return "音频";
    if (kind == "assets") return "资产";
    if (kind == "actor") return "Actor";
    if (kind == "material") return "材质";
    return kind;
}
}  // namespace

void PanelManager::create_main(int width, int height, std::uintptr_t parent_window) {
    if (!content_) return;
    parent_window_ = parent_window;
    open_panel({}, width, height);
}

void PanelManager::open_panel(const std::string& kind, int width, int height) {
    const bool main = kind.empty();
    const auto panel_id = main ? "corona.main" : "corona." + kind;
    for (auto& [id, panel] : panels_) {
        if (panel.open && panel.panel_id == panel_id) {
            panel.native_focus_requested = true;
            return;
        }
    }
    const auto view = content_->open({kind, width, height, parent_window_});
    if (!view) {
        CFW_LOG_ERROR("Could not open panel {}", panel_id);
        return;
    }
    const auto texture = UiTextureRegistry::instance().create(width, height);
    if (!is_valid_texture_id(texture)) {
        CFW_LOG_ERROR("Could not allocate {}x{} texture for panel {}", width, height, panel_id);
        content_->close(view);
        return;
    }
    auto& panel = panels_[++next_id_];
    panel.tab_id = next_id_;
    panel.view = view;
    panel.panel_id = panel_id;
    panel.panel_title = panel_title(kind);
    panel.main_workspace = main;
    panel.geometry = {width, height, 0, 0, 1, 1};
    panel.texture_id = texture;
}

void PanelManager::wait_for_work(std::chrono::milliseconds timeout) {
    if (timeout.count() <= 0) return;
    if (content_) {
        // Register once after SDL video initialization. The event has no
        // payload or native window and needs no callback into the service.
        static const auto wake_event = SDL_RegisterEvents(1);
        timeout = content_->prepare_wait(timeout, [] {
            if (!wake_event) return;
            SDL_Event event{};
            event.type = wake_event;
            SDL_PushEvent(&event);
        });
    }
    // A null output leaves the next event queued for InputRouter and ImGui.
    if (timeout.count() > 0) SDL_WaitEventTimeout(nullptr, static_cast<int>(timeout.count()));
}

void PanelManager::poll_events() {
    if (!content_) return;
    for (auto& event : content_->poll_events()) {
        using Kind = Panels::Event::Kind;
        if (event.kind == Kind::OpenPanel) {
            if (event.view && std::none_of(panels_.begin(), panels_.end(), [&](const auto& entry) {
                    return entry.second.open && entry.second.view == event.view;
                })) continue;
            open_panel(event.panel_kind, 420, 520);
            continue;
        }
        for (auto& [id, panel] : panels_) {
            if (panel.view != event.view) continue;
            if (event.kind == Kind::CaretChanged) panel.ime_caret = event.caret;
            if (event.kind == Kind::Closed || event.kind == Kind::Failed) {
                if (event.kind == Kind::Failed)
                    CFW_LOG_ERROR("Panel content creation failed for {}", panel.panel_id);
                panel.open = false;
            }
            break;
        }
    }
}

UiPanel* PanelManager::get_tab(int id) {
    auto it = panels_.find(id);
    return it == panels_.end() ? nullptr : &it->second;
}

void PanelManager::set_visible(UiPanel& panel, bool visible) {
    if (panel.visible == visible) return;
    if (content_->set_visible(panel.view, visible)) panel.visible = visible;
}

bool PanelManager::set_geometry(UiPanel& panel, Panels::Geometry geometry) {
    if (panel.geometry == geometry) return true;
    if (!content_->set_geometry(panel.view, geometry)) return false;
    panel.geometry = geometry;
    return true;
}

void PanelManager::update_texture(UiPanel& panel, int width, int height) {
    if (auto frame = content_->take_latest_frame(panel.view)) {
        if (!UiTextureRegistry::instance().update(panel.texture_id,
                width, height, frame->width, frame->height, frame->bgra)) {
            content_->request_redraw(panel.view);
        }
    }
}

void PanelManager::remove_tab(int id) {
    auto* panel = get_tab(id);
    if (!panel) return;
    if (panel->camera_view)
        CameraViewportManager::instance().unregister_view(id, panel->preserve_camera_open_on_close);
    content_->close(panel->view);
    UiTextureRegistry::instance().release(panel->texture_id);
    panels_.erase(id);
}

void PanelManager::shutdown() {
    input_.reset();
    while (!panels_.empty()) remove_tab(panels_.begin()->first);
    UiTextureRegistry::instance().shutdown();
}

}  // namespace Corona::Systems::UI
