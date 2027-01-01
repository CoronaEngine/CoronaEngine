#include "dynamic_bindings.h"

NB_MODULE(CoronaEngine, m) {
    m.doc() = "CoronaEngine reflected script API.";
    Corona::Script::Python::install_dynamic_bindings(m);
}
