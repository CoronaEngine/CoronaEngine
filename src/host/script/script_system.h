#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace Corona::Script::Python {
struct PythonAPI;
}

namespace Corona::Systems {

/// Plugin-owned script system. The host wraps the provider callbacks in its
/// adapter; this class no longer inherits Kernel::SystemBase or links an engine
/// C++ library.
class ScriptSystem {
   public:
    ScriptSystem();
    ~ScriptSystem();

    bool initialize();
    void update();
    void stop();
    void shutdown();

   private:
    std::unique_ptr<Script::Python::PythonAPI> python_api_;
    std::atomic<bool> runtime_entered_{false};
    std::mutex update_mutex_;
    std::condition_variable update_cv_;
    bool update_active_{false};
};

}  // namespace Corona::Systems
