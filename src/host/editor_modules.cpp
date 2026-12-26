#include <host/editor_reflection.h>
#include <services/reflection/registry.h>
#include <host/host_modules.h>
#include <host/plugin_host/plugin_host.h>

#include <reflection/registration.h>

#include <string>
#include <utility>

namespace Corona::Host {
namespace {

PluginHost& process_plugin_host() {
    static PluginHost host;
    return host;
}

}  // namespace

bool register_modules(std::string* error) {
    auto& registry = Reflection::runtime_registry();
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
    return true;
}

bool load_plugins(const Corona::Startup::StartupConfig& config, std::string* error) {
    return process_plugin_host().load(config.plugins, error);
}

void shutdown_plugins() {
    process_plugin_host().shutdown();
    Reflection::runtime_registry().close();
    Corona::Sdk::SceneReflection::uninstall();
}

}  // namespace Corona::Host
