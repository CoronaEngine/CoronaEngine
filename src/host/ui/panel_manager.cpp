#include "panel_manager.h"

#include <host/ui/sdl/sdl_window_manager.h>
#include <systems/display/display_surface_commands.h>
#include <horizon/core/logging.h>

namespace Corona::Systems::UI {

bool PanelManager::create_main(int width, int height, void* surface) {
    if (!content_) return true;
    const auto* window = SdlWindowManager::instance().find_by_surface(surface);
    if (workspace_ || !window || !window->is_main) return false;
    const auto view = content_->open({width, height, reinterpret_cast<std::uintptr_t>(surface)});
    if (!view) return false;
    DisplaySurfaceCommand bind{};
    bind.kind = DisplaySurfaceCommand::Kind::BindCpuView;
    bind.surface = surface;
    bind.surface_generation = window->generation;
    bind.cpu_reader = content_->acquire_frame_reader(view);
    const auto first = bind.first_present_ticket.emplace();
    if (!bind.cpu_reader || bind.cpu_reader.view() != view ||
        !DisplaySurfaceCommandChannel::instance().submit(std::move(bind))) {
        content_->close(view);
        return false;
    }
    auto& workspace = workspace_.emplace();
    workspace.view = view;
    workspace.geometry = {width, height, 0, 0, 1, 1};
    workspace.first_present = first;
    return true;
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
    // A null output leaves the next event queued for InputRouter.
    if (timeout.count() > 0) SDL_WaitEventTimeout(nullptr, static_cast<int>(timeout.count()));
}

bool PanelManager::poll_events() {
    if (!content_) return true;
    for (const auto& event : content_->poll_events()) {
        if (!workspace_ || event.view != workspace_->view) continue;
        using Kind = Panels::Event::Kind;
        if (event.kind == Kind::CaretChanged) workspace_->ime_caret = event.caret;
        if (event.kind == Kind::Closed || event.kind == Kind::Failed) {
            if (event.kind == Kind::Failed) CFW_LOG_ERROR("Workspace creation failed");
            return false;
        }
    }
    if (workspace_ && workspace_->first_present) {
        if (const auto result = workspace_->first_present->result()) {
            workspace_->first_present.reset();
            if (result->status != Display::DisplaySurfaceResult::Status::Succeeded) {
                CFW_LOG_ERROR("Workspace did not present: {}", result->message);
                return false;
            }
        }
    }
    return true;
}

bool PanelManager::sync_geometry(bool visible, Panels::Geometry geometry) {
    if (!workspace_) return false;
    auto& workspace = *workspace_;
    if (workspace.visible != visible) {
        if (!content_->set_visible(workspace.view, visible)) return false;
        workspace.visible = visible;
    }
    if (!visible) return false;
    if (workspace.geometry == geometry) return true;
    if (!content_->set_geometry(workspace.view, geometry)) return false;
    workspace.geometry = geometry;
    return true;
}

void PanelManager::shutdown() {
    input_.reset();
    if (workspace_) content_->close(workspace_->view);
    workspace_.reset();
}

}  // namespace Corona::Systems::UI
