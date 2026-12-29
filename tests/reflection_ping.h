#pragma once

#include <services/reflection/reflection.h>

namespace Corona::Tests {

inline Reflection::RegistrationResult register_ping(Reflection::Registry& registry) {
    Reflection::Registration batch{Reflection::Access::Api};
    batch.function("ping", +[](const std::string& message) { return "pong: " + message; })
        .param("message");
    return registry.commit(std::move(batch));
}

}  // namespace Corona::Tests
