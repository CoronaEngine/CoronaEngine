#include "kernel/core/kernel_context.h"

#include <memory>
#include <mutex>

#include "horizon/core/logging.h"

namespace Corona::Kernel {

std::unique_ptr<IEventStreamRegistry> create_event_stream_registry();
std::unique_ptr<ISystemManager> create_system_manager();

namespace {
std::mutex init_mutex;
}

KernelContext& KernelContext::instance() {
    if (auto* owned = Corona::RuntimeContext::find<KernelContext>()) return *owned;
    static KernelContext legacy;
    return legacy;
}

KernelContext::~KernelContext() {
    shutdown();
}

bool KernelContext::initialize() {
    std::lock_guard<std::mutex> lock(init_mutex);

    if (initialized_) {
        return true;
    }

    CoronaLogger::initialize();

    event_stream_registry_ = create_event_stream_registry();
    if (!event_stream_registry_) {
        return false;
    }

    system_manager_ = create_system_manager();
    if (!system_manager_) {
        return false;
    }

    initialized_ = true;
    CFW_LOG_INFO("Kernel initialized successfully");

    return true;
}

void KernelContext::shutdown() {
    std::lock_guard<std::mutex> lock(init_mutex);

    if (!initialized_) {
        return;
    }

    CFW_LOG_INFO("Shutting down kernel...");

    system_manager_.reset();
    event_stream_registry_.reset();

    initialized_ = false;
}

}  // namespace Corona::Kernel
