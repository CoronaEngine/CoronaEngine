#include <reflection/core/registry.h>
#include <host/host_modules.h>
#include <host/plugin_host/plugin_host.h>

#include <reflection/scene/registration.h>

#include <string>
#include <utility>

namespace Corona::Host {
bool register_modules(std::string* error, bool presentation) {
    if (!install_script_api(error)) return false;
    auto& registry = Reflection::runtime_registry();
    if (!Corona::Sdk::SceneReflection::install(registry)) {
        if (error) *error = "scene reflection registration failed";
        return false;
    }
    if (!presentation) return true;
    if (!register_presentation_modules(error)) {
        Corona::Sdk::SceneReflection::uninstall();
        return false;
    }
    return true;
}

void shutdown_modules() {
    Reflection::runtime_registry().close();
    Corona::Sdk::SceneReflection::uninstall();
}

}  // namespace Corona::Host
