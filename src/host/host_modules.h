#pragma once

#include <abi/script_services.h>
#include <host/script_binding.h>
#include <host/startup_config.h>

#include <cstdint>
#include <string>

namespace Corona::Host {

/// Register the dynamic functions and engine system providers of the host.
/// Must be called before engine.initialize().
bool register_modules(std::string* error, bool presentation = true);

/// Publish window and application services for graphical sessions.
bool register_presentation_modules(std::string* error, PageBindings bindings = {});

/// Load configured plugin modules after host modules are registered and before
/// engine.initialize(). Required modules must load with all dependencies.
bool load_plugins(const Corona::Startup::StartupConfig& config, std::string* error, int argc, char** argv,
                  const corona_script_command* command);
struct PluginFaults {
    std::uint32_t systems{};
    bool required{};
};
/// Includes mandatory service-only plugins, which have no system bit.
PluginFaults poll_plugin_failures();
bool has_plugin_system(std::uint32_t systems, std::string_view provider = {});
void shutdown_modules();

/// Shut down loaded plugins after engine.shutdown(). Modules remain loaded.
bool shutdown_plugins(std::uint32_t required_systems = 0);

/// The SDK system bitmask the selected host composition needs. Optional bits
/// are derived from the providers that host modules and plugins registered.
std::uint32_t engine_system_mask();

}  // namespace Corona::Host
