#include <corona/kernel/runtime_context.h>

namespace Corona {

namespace {

std::atomic<RuntimeContext*>& current_slot() {
    static std::atomic<RuntimeContext*> slot{nullptr};
    return slot;
}

}  // namespace

RuntimeContext::RuntimeContext() {
    // Nested contexts are allowed: the newest one wins and its destructor hands control back.
    previous_ = current_slot().load(std::memory_order_acquire);
    current_slot().store(this, std::memory_order_release);
}

RuntimeContext::~RuntimeContext() {
    // Only the context that is actually current may restore the previous one: a context can
    // outlive a newer sibling if the caller destroys them out of order.
    if (current_slot().load(std::memory_order_acquire) == this) {
        current_slot().store(previous_, std::memory_order_release);
    }
    // The services die here, in reverse insertion order, rather than during process teardown.
    owned_.clear();
}

RuntimeContext* RuntimeContext::current() noexcept {
    return current_slot().load(std::memory_order_acquire);
}

}  // namespace Corona
