#include <corona/kernel/runtime_context.h>

namespace Corona {

RuntimeContext::RuntimeContext() {
    // One engine per process: a context simply becomes the current one. Scenes, not
    // engines, are how a process holds several worlds.
    slot().store(this, std::memory_order_release);
}

RuntimeContext::~RuntimeContext() {
    // Only the context that is actually current may clear it: a stale context must not
    // detach its successor.
    if (slot().load(std::memory_order_acquire) == this) {
        slot().store(nullptr, std::memory_order_release);
    }
    // The services die here, in reverse insertion order, rather than during process teardown.
    while (!owned_.empty()) {
        owned_.pop_back();
    }
    index_.clear();
}


}  // namespace Corona