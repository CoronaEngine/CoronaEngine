#include <host/host_dynamic.h>

namespace Corona::Host {

Reflection::RegistrationResult register_host_dynamic_functions(Reflection::Registry& registry) {
    Reflection::Registration batch{Reflection::Access::Api};
    batch.function("ping", +[](const std::string& message) { return "pong: " + message; })
        .param("message");
    return registry.commit(std::move(batch));
}

}  // namespace Corona::Host
