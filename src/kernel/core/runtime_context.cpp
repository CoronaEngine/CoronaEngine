#include <corona/kernel/runtime_context.h>

namespace Corona {

RuntimeContext::RuntimeContext() {
    // Nested contexts are allowed: the newest one wins and its destructor hands control back.
    previous_ = slot().load(std::memory_order_acquire);
    slot().store(this, std::memory_order_release);
}

RuntimeContext::~RuntimeContext() {
    // Only the context that is actually current may restore the previous one: a context can
    // outlive a newer sibling if the caller destroys them out of order.
    if (slot().load(std::memory_order_acquire) == this) {
        slot().store(previous_, std::memory_order_release);
    }
    // The services die here, in reverse insertion order, rather than during process teardown.
    while (!owned_.empty()) {
        owned_.pop_back();
    }
    index_.clear();
}


}  // namespace Corona