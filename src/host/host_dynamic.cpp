#include <host/host_dynamic.h>

namespace Corona::Host {

Reflection::RegistrationResult register_host_dynamic_functions(Reflection::Registry& registry) {
    Reflection::Registration batch;
    batch.function("ping", +[](const std::string& message) { return "pong: " + message; })
        .param("message").expose_to_scripts();
    return registry.commit(std::move(batch));
}

}  // namespace Corona::Host
