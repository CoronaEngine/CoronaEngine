#pragma once

#include <host/panels/panel_content.h>
#include <host/ui/input_router.h>
#include <systems/common/display_surface_lifecycle.h>

#include <memory>
#include <optional>
#include <utility>

namespace Corona::Systems::UI {

// One native client, one document. Individual tools live inside the page.
struct Workspace {
    Panels::ViewId view{};
    Panels::Geometry geometry{};
    Panels::Rect ime_caret{0, 0, 1, 18};
    bool visible = true;
    std::optional<Display::SurfaceCompletionTicket> first_present;
};

class PanelManager {
   public:
    explicit PanelManager(std::unique_ptr<Panels::PanelContent> content)
        : content_(std::move(content)), input_(content_.get()) {}
    bool create_main(int width, int height, void* surface);
    void wait_for_work(std::chrono::milliseconds timeout);
    bool poll_events();
    void shutdown();
    InputRouter& input() { return input_; }
    const Workspace* workspace() const { return workspace_ ? &*workspace_ : nullptr; }
    bool sync_geometry(bool visible, Panels::Geometry geometry);

   private:
    std::unique_ptr<Panels::PanelContent> content_;
    InputRouter input_;
    std::optional<Workspace> workspace_;
};

}  // namespace Corona::Systems::UI
