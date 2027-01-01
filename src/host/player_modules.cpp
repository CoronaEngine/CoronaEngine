#include <services/reflection/registry.h>
#include <host/host_modules.h>

#include <reflection/registration.h>

#include <string>
#include <utility>

namespace Corona::Host {
bool register_modules(std::string* error, bool presentation) {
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
