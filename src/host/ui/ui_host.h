#pragma once

namespace Corona::Systems::UI {

/// Register the UI system provider and its main-thread presentation pump with
/// the core engine extensions. Must be called before engine.initialize().
bool register_engine_module();

}  // namespace Corona::Systems::UI
