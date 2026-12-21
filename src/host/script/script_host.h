#pragma once

namespace Corona::Script::Python {

/// Register the embedded Python host system provider with the core engine
/// extensions. Must be called before engine.initialize().
bool register_engine_module();

}  // namespace Corona::Script::Python
