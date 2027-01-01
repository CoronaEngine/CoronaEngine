#include <script_system.h>

#include <plugin_logging.h>
#include <python/python_api.h>

#include <cstdio>

namespace Corona::Systems {

ScriptSystem::ScriptSystem()
    : python_api_(std::make_unique<Script::Python::PythonAPI>()) {}

ScriptSystem::~ScriptSystem() = default;

bool ScriptSystem::initialize() {
    CFW_LOG_NOTICE("event=script.system.initializing");
    if (!python_api_->initializeInterpreter()) {
        CFW_LOG_ERROR("event=script.system.python_init_failed");
        // A failed system is excluded from the manager's shutdown pass.
        python_api_->shutdown();
        return false;
    }
    return true;
}

void ScriptSystem::stop() {
    python_api_->request_stop();
    stop_requested_.store(true);
    stop_requested_.notify_all();
}

void ScriptSystem::log_stop_timeout() const noexcept {
    // The worker may own the GIL. Only inspect native snapshots here.
    try {
        const auto diagnostics = python_api_->shutdown_diagnostics();
        std::fprintf(stderr, "%s\n", diagnostics.c_str());
        std::fflush(stderr);
        CFW_LOG_CRITICAL("{}", diagnostics);
    } catch (...) {
        // Diagnostics must not prevent the host's timeout policy.
    }
}

void ScriptSystem::update() {
    if (stop_requested_.load()) return;
    python_api_->enter_runtime();
    // The Python loop is single-use. After failure the editor can stay open
    // indefinitely, so park this worker until stop() instead of polling at 60 Hz.
    stop_requested_.wait(false);
}

void ScriptSystem::shutdown() {
    CFW_LOG_NOTICE("event=script.system.shutting_down");
    if (python_api_) {
        python_api_->shutdown();
    }
}

}  // namespace Corona::Systems
