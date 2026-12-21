#include "imgui_workspace.h"

#include <imgui_internal.h>

namespace Corona::Systems::UI {

namespace {
// The HTML editor owns the top bar (36px) and project bar (30px); the bottom line is the
// status bar (24px). Native docks live strictly between them so a docked panel can never
// cover the toolbar.
constexpr float kDockTop = 66.0f;
constexpr float kDockBottom = 24.0f;
}  // namespace

void draw_editor_dockspace(ImGuiID id, const ImGuiViewport* viewport) {
    const ImVec2 pos(viewport->Pos.x, viewport->Pos.y + kDockTop);
    const ImVec2 size(viewport->Size.x,
                      viewport->Size.y - kDockTop - kDockBottom);
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::Begin("##Corona.DockHost", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus);
    ImGui::DockSpace(id, ImVec2(0, 0), ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

bool begin_main_workspace() {
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowDockID(0);
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    const bool visible = ImGui::Begin(kMainWorkspaceName, nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoScrollWithMouse);
    // Keep both draw order and hit testing behind the dock host and its panels.
    // Clicking the scene must never raise the full-window CEF image over them.
    ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
    return visible;
}

void end_main_workspace() {
    ImGui::End();
    ImGui::PopStyleVar(2);
}

}  // namespace Corona::Systems::UI
