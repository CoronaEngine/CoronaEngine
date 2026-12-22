#include <host/host_dynamic.h>
#include <host/host_modules.h>
#include <host/plugin_host/plugin_host.h>

#include <CoronaEngine.h>
#include <core/engine_extensions.h>
#include <host/editor_bridge/editor_host.h>
#include <host/scene_bridge/scene_bridge.h>
#if CORONA_ENABLE_CEF
#include <host/ui/ui_host.h>
#include <host/ui/cef/dynamic_bridge.h>
#endif

#include <optional>
#include <string>
#include <utility>

namespace Corona::Host {
namespace {

Reflection::RegistrationResult host_functions;
#if CORONA_ENABLE_CEF
Reflection::RegistrationResult editor_ui;
#endif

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

bool register_modules(std::string* error) {
    auto& registry = Reflection::runtime_registry();
    auto functions = register_host_dynamic_functions(registry);
    if (!functions.ok()) {
        if (error) *error = functions.error();
        return false;
    }
    if (!Corona::Sdk::Bridge::register_scene_bridge(registry)) {
        if (error) *error = "scene bridge registration failed";
        return false;
    }
    if (!Editor::register_editor_bridge(registry)) {
        Corona::Sdk::Bridge::unregister_scene_bridge();
        if (error) *error = "editor bridge registration failed";
        return false;
    }
#if CORONA_ENABLE_CEF
    auto tools = Corona::Systems::UI::register_editor_ui_functions(registry);
    if (!tools.ok() || !Corona::Systems::UI::register_engine_module()) {
        if (error) *error = tools.ok() ? "UI host module registration failed" : tools.error();
        Editor::unregister_editor_bridge();
        Corona::Sdk::Bridge::unregister_scene_bridge();
        return false;
    }
    editor_ui = std::move(tools);
#endif
    host_functions = std::move(functions);
    return true;
}

bool load_plugins(const Corona::Startup::StartupConfig& config, std::string* error) {
    return process_plugin_host().load(config.plugins, error);
}

void shutdown_plugins() {
    process_plugin_host().shutdown();
    Reflection::runtime_registry().close();
#if CORONA_ENABLE_CEF
    editor_ui.reset();
#endif
    Editor::unregister_editor_bridge();
    Corona::Sdk::Bridge::unregister_scene_bridge();
    host_functions.reset();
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
