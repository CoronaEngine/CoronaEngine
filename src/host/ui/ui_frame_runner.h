#pragma once

#include <SDL3/SDL.h>
#include <host/panels/panel_input.h>

namespace Corona::Systems::UI {

class PanelManager;
bool initialize_sdl_ui(SDL_Window*& window);
void shutdown_sdl_ui(SDL_Window*& window);

struct UiFrameContext {
    SDL_Window* window;
    bool* running;
    PanelManager* panels;
};

class UiFrameRunner {
   public:
    void run_frame(UiFrameContext& context);

   private:
    void sync_workspace(UiFrameContext& context, bool game_ui);
    void sync_platform_input(PanelManager& panels);
    bool mouse_captured_ = false;
    SDL_WindowID text_window_ = 0;
    Panels::ViewId text_view_{};
};

}  // namespace Corona::Systems::UI
