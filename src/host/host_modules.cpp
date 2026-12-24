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

bool register_presentation_modules(std::string* error) {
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
    content = Html::create_panel_content(std::move(html), Utils::path_to_utf8(GameLaunch::frontend_index_path()));
#endif
    if (!Systems::UI::register_engine_module(std::move(content))) {
#if CORONA_ENABLE_CEF
        unregister_engine_system_provider(kEngineSystemHtml);
#endif
        if (error) *error = "UI host module registration failed";
        return false;
    }
#endif
#if CORONA_ENABLE_CEF
    Html::install_dynamic_event_sink();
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
