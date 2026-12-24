#include <host/host_modules.h>

#include <CoronaEngine.h>
#include <core/engine_extensions.h>
#if CORONA_ENABLE_UI
#include <host/ui/ui_host.h>
#if CORONA_ENABLE_CEF
#include <host/game_launch.h>
#include <host/html/html_panel_content.h>
#include <utils/path_utils.h>
#endif
#endif
#if CORONA_ENABLE_CEF
#include <host/html/dynamic_bridge.h>
#include <host/html/html_host.h>
#include <host/html/html_service.h>
#include <host/html/html_system.h>
#endif

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace Corona::Host {

std::optional<int> bootstrap_process(int argc, char* argv[]) {
#if CORONA_ENABLE_CEF
    return Corona::Html::initialize_for_process(argc, argv);
#else
    (void)argc;
    (void)argv;
    return std::nullopt;
#endif
}

bool register_presentation_modules(std::string* error, [[maybe_unused]] bool editor) {
#if CORONA_ENABLE_CEF
    auto html = Html::create_html_service();
    if (!Html::register_engine_module(html)) {
        if (error) *error = "HTML host module registration failed";
        return false;
    }
#endif
#if CORONA_ENABLE_UI
    std::unique_ptr<Panels::PanelContent> content;
#if CORONA_ENABLE_CEF
    const auto entry = Utils::path_to_utf8(GameLaunch::frontend_index_path());
    std::set<std::string> native;
    if (editor && GameLaunch::game_project_directory().empty()) {
        native = {
            "editor.create_panel", "editor.pick_path",
            "actor.info", "actor.set_materials", "actor.animation_state", "actor.play_animation",
            "actor.pause_animation", "actor.stop_animation", "actor.set_animation_speed",
            "actor.set_animation_loop", "camera.list", "camera.create", "camera.destroy",
            "camera.set_pose", "camera.set_view", "camera.set_active", "camera.vision",
            "camera.set_vision", "scene.request_screenshot", "scene.screenshot_state",
            "model.import", "model.state", "model.release",
        };
    }
    Html::configure_page_bridge(entry, std::move(native), [] {
        return GameLaunch::environment("CORONA_UI_RPC");
    });
    content = Html::create_panel_content(std::move(html), entry);
#endif
    if (!Systems::UI::register_engine_module(std::move(content))) {
#if CORONA_ENABLE_CEF
        unregister_engine_system_provider(kEngineSystemHtml);
#endif
        if (error) *error = "UI host module registration failed";
        return false;
    }
#endif
    return true;
}

std::uint32_t engine_system_mask() {
    std::uint32_t systems = Corona::Sdk::kSystemGeometry | Corona::Sdk::kSystemMechanics |
                            Corona::Sdk::kSystemAcoustics | Corona::Sdk::kSystemOptics |
                            Corona::Sdk::kSystemDisplay | Corona::Sdk::kSystemNetwork;
    if (Corona::has_engine_system_provider(Corona::kEngineSystemHtml)) {
        systems |= Corona::Sdk::kSystemHtml;
    }
    if (Corona::has_engine_system_provider(Corona::kEngineSystemUi)) {
        systems |= Corona::Sdk::kSystemUi;
    }
    if (Corona::has_engine_system_provider(Corona::kEngineSystemScript)) {
        systems |= Corona::Sdk::kSystemScript;
    }
    return systems;
}

}  // namespace Corona::Host
