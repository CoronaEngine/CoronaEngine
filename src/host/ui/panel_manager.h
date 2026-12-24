#pragma once

#include <host/panels/panel_content.h>
#include "input_router.h"
#include <kernel/entity_id.h>
#include <systems/common/camera_command_authority.h>
#include "vulk/ui_texture_registry.h"

#include <map>
#include <memory>
#include <string>
#include <utility>

namespace Corona::Systems::UI {

// Main-thread layout and presentation state. A view handle is the only link
// to the document. No paint buffer or backend callback can reference a panel.
struct UiPanel {
    int tab_id = -1;
    Panels::ViewId view;
    std::string panel_id;
    std::string panel_title;
    bool main_workspace = false;
    bool camera_view = false;
    bool open = true;
    bool visible = true;
    bool native_focus_requested = false;
    bool laid_out = false;
    int initial_x = 180, initial_y = 120;
    UiTextureId texture_id = k_invalid_texture_id;
    Panels::Geometry geometry{};
    Panels::Rect ime_caret{0, 0, 1, 18};

    bool preserve_camera_open_on_close = false;
    EntityId web_camera_handle = 0;
    std::shared_ptr<CameraCommandAuthority> web_camera_authority;
    int web_camera_x = 0, web_camera_y = 0;
    int web_camera_width = 0, web_camera_height = 0;
    int web_camera_render_width = 0, web_camera_render_height = 0;
};

class PanelManager {
   public:
    explicit PanelManager(std::unique_ptr<Panels::PanelContent> content)
        : content_(std::move(content)), input_(content_.get()) {}
    void create_main(int width, int height, std::uintptr_t parent_window);
    // The caller owns the native event queue and the presentation deadline.
    void wait_for_work(std::chrono::milliseconds timeout);
    void poll_events();
    void shutdown();

    auto& panels() { return panels_; }
    InputRouter& input() { return input_; }
    UiPanel* get_tab(int id);
    void remove_tab(int id);
    void set_visible(UiPanel& panel, bool visible);
    bool set_geometry(UiPanel& panel, Panels::Geometry geometry);
    void update_texture(UiPanel& panel, int width, int height);

   private:
    void open_panel(const std::string& kind, int width, int height);

    std::unique_ptr<Panels::PanelContent> content_;
    InputRouter input_;
    std::map<int, UiPanel> panels_;
    std::uintptr_t parent_window_ = 0;
    int next_id_ = 0;
};

}  // namespace Corona::Systems::UI
