#pragma once

#include <nanobind/nanobind.h>

namespace Corona::Script::Python {

// Publish generated types, namespaces and the index of those same callables.
void install_dynamic_bindings(nanobind::module_& module);
void refresh_dynamic_bindings();

}  // namespace Corona::Script::Python
