#include <host/script/script_system.h>

#include <host/script/plugin_logging.h>
#include <host/script/python/python_api.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

#if defined(_WIN32)
#    include <windows.h>
#endif

namespace Corona::Systems {

ScriptSystem::ScriptSystem()
    : python_api_(std::make_unique<Script::Python::PythonAPI>()) {}

ScriptSystem::~ScriptSystem() = default;

bool ScriptSystem::initialize() {
    CFW_LOG_NOTICE("event=script.system.initializing");
    if (!python_api_->initializeInterpreter()) {
        CFW_LOG_ERROR("event=script.system.python_init_failed");
        return false;
    }
    return true;
}

void ScriptSystem::stop() {
    if (!python_api_) {
        return;
    }
    stop_requested_.store(true, std::memory_order_release);
    python_api_->request_stop();

    constexpr auto kShutdownTimeout = std::chrono::seconds(3);
    std::unique_lock update_lock(update_mutex_);
    if (!update_cv_.wait_for(update_lock, kShutdownTimeout,
                             [this] { return !update_active_; })) {
        update_lock.unlock();
        CFW_LOG_ERROR(
            "ScriptSystem: Python worker did not stop within {} seconds; terminating process",
            kShutdownTimeout.count());
        const auto diagnostics = python_api_->shutdown_diagnostics();
        std::cerr << diagnostics << std::endl;
#if defined(_WIN32)
        ::OutputDebugStringA((diagnostics + "\n").c_str());
#endif
        CFW_LOG_CRITICAL("{}", diagnostics);
        CFW_LOG_FLUSH();
        std::cerr.flush();
#if defined(_WIN32)
        ::TerminateProcess(::GetCurrentProcess(), 1);
#else
        std::_Exit(1);
#endif
    }
}

void ScriptSystem::update() {
    {
        std::lock_guard lock(update_mutex_);
        update_active_ = true;
    }
    const auto finish_update = [this] {
        {
            std::lock_guard lock(update_mutex_);
            update_active_ = false;
        }
        update_cv_.notify_all();
    };
    struct UpdateGuard {
        decltype(finish_update)& finish;

        ~UpdateGuard() {
            finish();
        }
    } guard{finish_update};

    if (stop_requested_.load(std::memory_order_acquire)) {
        return;
    }
    python_api_->enter_runtime();
}

void ScriptSystem::shutdown() {
    CFW_LOG_NOTICE("event=script.system.shutting_down");
    if (python_api_) {
        python_api_->shutdown();
    }
}

}  // namespace Corona::Systems
