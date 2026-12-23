#pragma once

#include <services/reflection/reflection.h>

namespace Corona::Host {

/// Keep the returned registration alive until all script consumers have stopped.
[[nodiscard]] Reflection::RegistrationResult register_host_dynamic_functions(Reflection::Registry& registry);

}  // namespace Corona::Host
