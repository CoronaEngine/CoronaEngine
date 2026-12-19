#include "host_ui.h"

#include <CoronaEngine.h>

#include "sdk/engine_impl.h"

#include <mutex>

namespace Corona::Sdk {

bool pump_host_ui(Engine& engine) {
    if (engine.impl_ == nullptr) return false;
    // Not the host mutex: the pump must not queue behind a tick, or ticking on a worker thread
    // would stall the UI.
    std::lock_guard<std::mutex> ui_lock(engine.impl_->ui_mutex);
    if (engine.impl_->runtime == nullptr) return false;
    return engine.impl_->runtime->pump_ui();
}

}  // namespace Corona::Sdk
