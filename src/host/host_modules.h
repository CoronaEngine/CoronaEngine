#pragma once

#include <cstdint>
#include <optional>

namespace Corona::Host {

/// Perform the process-level bootstrap the selected host composition needs
/// (currently the CEF library load / helper subprocess dispatch). Returns an
/// exit code when the process must stop here, otherwise nullopt.
std::optional<int> bootstrap_process(int argc, char* argv[]);

/// Register the dynamic functions and engine system providers of the host.
/// Must be called before engine.initialize().
void register_modules();

/// The SDK system bitmask the selected host composition needs.
std::uint32_t engine_system_mask();

}  // namespace Corona::Host
