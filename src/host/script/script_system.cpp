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
    stop_requested_.store(true);
    python_api_->request_stop();

    constexpr auto kShutdownTimeout = std::chrono::seconds(3);
    if (!update_progress_.wait_until(std::chrono::steady_clock::now() + kShutdownTimeout,
                                     [this] { return !update_active_.load(); })) {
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
    update_active_.store(true);
    const auto finish_update = [this] {
        update_active_.store(false);
        update_progress_.notify();
    };
    struct UpdateGuard {
        decltype(finish_update)& finish;

        ~UpdateGuard() {
            finish();
        }
    } guard{finish_update};

    if (stop_requested_.load()) {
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
