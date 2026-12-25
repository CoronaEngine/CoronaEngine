#include <host/editor_reflection.h>
#include <host/host_dynamic.h>
#include <host/host_modules.h>
#include <host/plugin_host/plugin_host.h>

#include <reflection/registration.h>

#include <string>
#include <utility>

namespace Corona::Host {
namespace {

Reflection::RegistrationResult host_functions;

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
    if (!Corona::Sdk::SceneReflection::install(registry)) {
        if (error) *error = "scene reflection registration failed";
        return false;
    }
    PageBindings page;
#if CORONA_ENABLE_CEF && CORONA_ENABLE_UI
    page.file_dialog = "editor.pick_path";
    page.reflection = &editor_reflection;
#endif
    if (!register_presentation_modules(error, std::move(page))) {
        Corona::Sdk::SceneReflection::uninstall();
        return false;
    }
    host_functions = std::move(functions);
    return true;
}

bool load_plugins(const Corona::Startup::StartupConfig& config, std::string* error) {
    return process_plugin_host().load(config.plugins, error);
}

void shutdown_plugins() {
    process_plugin_host().shutdown();
    Reflection::runtime_registry().close();
    Corona::Sdk::SceneReflection::uninstall();
    host_functions.reset();
}

}  // namespace Corona::Host
