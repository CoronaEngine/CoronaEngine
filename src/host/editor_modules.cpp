#include <host/host_dynamic.h>
#include <host/host_modules.h>
#include <host/plugin_host/plugin_host.h>

#include <CoronaEngine.h>
#include <core/engine_extensions.h>
#include <horizon/core/logging.h>
#include <host/editor_bridge/editor_host.h>
#include <host/scene_bridge/scene_bridge.h>
#if CORONA_ENABLE_CEF
#include <host/ui/ui_host.h>
#endif

#include <optional>
#include <string>

namespace Corona::Host {
namespace {

PluginHost& process_plugin_host() {
    static PluginHost host;
    return host;
}

}  // namespace

std::optional<int> bootstrap_process(int argc, char* argv[]) {
#if CORONA_ENABLE_CEF
    return Corona::Systems::UI::initialize_cef_for_process(argc, argv);
#else
    (void)argc;
    (void)argv;
    return std::nullopt;
#endif
}

void register_modules() {
    register_host_dynamic_functions();
    Corona::Sdk::Bridge::register_scene_bridge();
    Corona::Host::Editor::register_editor_bridge();
#if CORONA_ENABLE_CEF
    if (!Corona::Systems::UI::register_engine_module()) {
        CFW_LOG_ERROR("[Main] Failed to register the UI host module");
    }
#endif
}

bool load_plugins(const Corona::Startup::StartupConfig& config, std::string* error) {
    return process_plugin_host().load(config.plugins, error);
}

void shutdown_plugins() {
    process_plugin_host().shutdown();
}

std::uint32_t engine_system_mask() {
    std::uint32_t systems = Corona::Sdk::kSystemGeometry | Corona::Sdk::kSystemMechanics |
                            Corona::Sdk::kSystemAcoustics | Corona::Sdk::kSystemOptics |
                            Corona::Sdk::kSystemDisplay | Corona::Sdk::kSystemNetwork;
    if (Corona::has_engine_system_provider(Corona::kEngineSystemUi)) {
        systems |= Corona::Sdk::kSystemUi;
    }
    if (Corona::has_engine_system_provider(Corona::kEngineSystemScript)) {
        systems |= Corona::Sdk::kSystemScript;
    }
    return systems;
}

}  // namespace Corona::Host
