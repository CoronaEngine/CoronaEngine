#pragma once

#include <host/script_binding.h>
#include <host/startup_config.h>

#include <cstdint>
#include <optional>
#include <string>

namespace Corona::Host {

/// Perform the process-level bootstrap the selected host composition needs
/// (CEF library load and rejection of helper process arguments). Returns an
/// exit code when the process must stop here, otherwise nullopt.
std::optional<int> bootstrap_process(int argc, char* argv[]);

/// Register the dynamic functions and engine system providers of the host.
/// Must be called before engine.initialize().
bool register_modules(std::string* error, bool presentation = true);

/// Editor and Player share the same independent HTML and UI providers.
bool register_presentation_modules(std::string* error, PageBindings bindings = {});

/// Load configured plugin modules after host modules are registered and before
/// engine.initialize(). A listed enabled plugin that fails to load fails startup.
bool load_plugins(const Corona::Startup::StartupConfig& config, std::string* error);

/// Shut down loaded plugins after engine.shutdown(). Modules remain loaded.
void shutdown_plugins();

/// The SDK system bitmask the selected host composition needs. Optional bits
/// are derived from the providers that host modules and plugins registered.
std::uint32_t engine_system_mask();

}  // namespace Corona::Host
