#pragma once
#include <SDL3/SDL.h>
#include <host/panels/panel_input.h>
#include <memory>
namespace Corona::Systems { class VulkanBackend; }
namespace Corona::Systems::UI {
class PanelManager;
bool initialize_sdl_ui(SDL_Window*& window, std::unique_ptr<VulkanBackend>& backend);
void shutdown_sdl_ui(SDL_Window*& window, std::unique_ptr<VulkanBackend>& backend);
struct UiFrameContext {
    SDL_Window* window = nullptr;
    VulkanBackend* vulkan_backend = nullptr;
    bool* running = nullptr;
    PanelManager* panels = nullptr;
};
class UiFrameRunner {
 public:
    void run_frame(UiFrameContext& context, bool present);
 private:
    void render_frame(UiFrameContext& context, bool game_ui);
    void sync_platform_input(PanelManager& panels);
    bool mouse_captured_ = false;
    SDL_WindowID text_window_ = 0;
    Panels::ViewId text_view_{};
    unsigned int dockspace_ = 0;
};
}
