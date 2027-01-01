#include <host/host_modules.h>

#include <CoronaEngine.h>
#include <core/engine_extensions.h>
#include <host/plugin_host/plugin_host.h>
#if CORONA_ENABLE_UI
#include <host/ui/ui_host.h>
#endif
#include <host/application_services.h>
#include <horizon/core/logging.h>

#include <utility>

namespace Corona::Host {
namespace {
std::unique_ptr<PluginHost> process_plugins;

PageBindings page_bindings;
bool presentation_requested = false;
}  // namespace

bool register_presentation_modules(std::string* error, PageBindings bindings) {
    page_bindings = std::move(bindings);
    presentation_requested = true;
#if CORONA_ENABLE_UI
    if (!Systems::UI::register_engine_module()) {
        if (error) *error = "UI host module registration failed";
        return false;
    }
#endif
    return true;
}

bool load_plugins(const Startup::StartupConfig& config, std::string* error,
                  int argc, char** argv, const corona_script_command* command) {
    if (process_plugins) {
        if (error) *error = "plugins already loaded";
        return false;
    }
    process_plugins = std::make_unique<PluginHost>();
    auto& host = *process_plugins;
    if (command && !host.provide_service(CORONA_SCRIPT_COMMAND_SERVICE, 1, command, sizeof(*command))) {
        if (error) *error = "failed to publish script command";
        return false;
    }
    if (presentation_requested &&
        (!publish_application_services(host, argc, argv, std::move(page_bindings)) ||
         !publish_presentation(host))) {
        if (error) *error = "failed to publish application services";
        return false;
    }
    const bool loaded = host.load(config.plugins, error);
    for (const auto& plugin : host.plugins()) {
        if (plugin.state == PluginState::Failed || plugin.state == PluginState::Blocked) {
            CFW_LOG_WARNING("[Plugin:{}] unavailable: {}", plugin.name, plugin.error);
        }
    }
    if (!loaded) return false;
    if (presentation_requested && !install_presentation()) {
        if (error) *error = "conflicting presentation providers";
        return false;
    }
    return true;
}

bool has_plugin_system(std::uint32_t systems, std::string_view provider) {
    if (!process_plugins || !process_plugins->has_system(systems)) return false;
    if (provider.empty()) return true;
    const auto* info = process_plugins->find_plugin(provider);
    return info && info->state == PluginState::Active && (info->systems & systems) == systems;
}

PluginFaults poll_plugin_failures() {
    PluginFaults faults;
    if (process_plugins) {
        for (const auto& failure : process_plugins->take_failures()) {
            CFW_LOG_ERROR("[Plugin:{}] runtime failure: {}", failure.name, failure.message);
            faults.systems |= failure.systems;
            faults.required |= failure.required;
        }
    }
    return faults;
}

bool shutdown_plugins(std::uint32_t required_systems) {
    // The engine has stopped all clients. Keep borrowed service tables alive
    // through the final plugin shutdown callback and registry destruction.
    const bool success = !process_plugins || process_plugins->shutdown(required_systems);
    process_plugins.reset();
    release_presentation();
    presentation_requested = false;
    shutdown_modules();
    return success;
}

std::uint32_t engine_system_mask() {
    std::uint32_t systems = Corona::Sdk::kSystemGeometry | Corona::Sdk::kSystemMechanics |
                            Corona::Sdk::kSystemAcoustics | Corona::Sdk::kSystemOptics |
                            Corona::Sdk::kSystemDisplay | Corona::Sdk::kSystemNetwork;
    if (Corona::has_engine_system_provider(Corona::kEngineSystemPresentation)) {
        systems |= Corona::Sdk::kSystemPresentation;
    }
    if (Corona::has_engine_system_provider(Corona::kEngineSystemUi)) {
        systems |= Corona::Sdk::kSystemUi;
    }
    if (Corona::has_engine_system_provider(Corona::kEngineSystemScript)) {
        systems |= Corona::Sdk::kSystemScript;
    }
    if (Corona::has_engine_system_provider(Corona::kEngineSystemExtension)) {
        systems |= Corona::Sdk::kSystemExtension;
    }
    return systems;
}

}  // namespace Corona::Host
