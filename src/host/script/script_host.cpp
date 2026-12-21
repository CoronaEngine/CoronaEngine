#include <host/script/script_host.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <host/script/script_system.h>

#include <memory>
#include <utility>

namespace Corona::Script::Python {

bool register_engine_module() {
    EngineSystemProvider provider;
    provider.bit = kEngineSystemScript;
    provider.name = "Script";
    provider.create = []() -> std::shared_ptr<Kernel::ISystem> {
        return std::make_shared<Corona::Systems::ScriptSystem>();
    };
    return register_engine_system_provider(std::move(provider));
}

}  // namespace Corona::Script::Python
