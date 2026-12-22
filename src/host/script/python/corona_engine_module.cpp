#include "host/script/python/engine_scripts.h"
#include <nanobind/nanobind.h>
#include "dynamic_bindings.h"

// Host entries take precedence over names discovered through the reflection table.
NB_MODULE(CoronaEngine, m) {
    m.doc() = "CoronaEngine host services and reflected script API.";
    EngineScripts::BindHostSupport(m);
    Corona::Script::Python::install_dynamic_bindings(m);
}
