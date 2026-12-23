#pragma once

#include <optional>

namespace Corona::Systems::UI {

/// Perform the CEF process bootstrap (macOS framework load and helper subprocess
/// dispatch). Returns an exit code when this process is a CEF helper or the
/// framework failed to load, otherwise nullopt.
std::optional<int> initialize_cef_for_process(int argc, char* argv[]);

/// Register the UI system provider and its main-thread presentation pump with
/// the core engine extensions. Must be called before engine.initialize().
bool register_engine_module();

}  // namespace Corona::Systems::UI
