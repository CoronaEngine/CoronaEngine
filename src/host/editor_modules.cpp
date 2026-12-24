#include <host/host_dynamic.h>
#include <host/host_modules.h>
#include <host/plugin_host/plugin_host.h>

#include <host/scene_bridge/scene_bridge.h>
#if CORONA_ENABLE_CEF && CORONA_ENABLE_UI
#include <host/html/dynamic_bridge.h>
#endif

#include <string>
#include <utility>

namespace Corona::Host {
namespace {

Reflection::RegistrationResult host_functions;
#if CORONA_ENABLE_CEF && CORONA_ENABLE_UI
Reflection::RegistrationResult editor_ui;
#endif

PluginHost& process_plugin_host() {
    static PluginHost host;
    return host;
}

}  // namespace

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
#if CORONA_ENABLE_CEF && CORONA_ENABLE_UI
    auto tools = Html::register_editor_ui_functions(registry);
    if (!tools.ok()) {
        if (error) *error = tools.error();
        Corona::Sdk::Bridge::unregister_scene_bridge();
        return false;
    }
#endif
    if (!register_presentation_modules(error)) {
        Corona::Sdk::Bridge::unregister_scene_bridge();
        return false;
    }
#if CORONA_ENABLE_CEF && CORONA_ENABLE_UI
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
#if CORONA_ENABLE_CEF && CORONA_ENABLE_UI
    editor_ui.reset();
#endif
    Corona::Sdk::Bridge::unregister_scene_bridge();
    host_functions.reset();
}

}  // namespace Corona::Host
