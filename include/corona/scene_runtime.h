#pragma once

// Scene-only engine assembly. It exists so the scene SDK can be shipped as one shared library:
// this translation unit references only kernel, resource, geometry, mechanics, optics and
// acoustics. Nothing here pulls the UI, the script host or the network stack, which is what would
// otherwise drag libcef and python313 into the SDK binary.

#include <corona/engine.h>
#include <corona/kernel/runtime_context.h>

#include <memory>

namespace Corona::Kernel {
class KernelContext;
}

namespace Corona {

class SceneRuntime {
   public:
    SceneRuntime();
    ~SceneRuntime();

    SceneRuntime(const SceneRuntime&) = delete;
    SceneRuntime& operator=(const SceneRuntime&) = delete;

    /// Assemble the scene systems named by `options.systems`. Options naming UI, Script or
    /// Network are rejected: this runtime has no such systems to register.
    bool initialize(const EngineOptions& options);

    /// Start the system threads without entering a blocking loop.
    bool start();

    /// Advance one frame.
    void step();

    /// No UI in this assembly: nothing to pump, always false. It exists so the scene SDK can
    /// treat both runtimes the same way.
    bool pump_ui();

    void shutdown();

    /// 宿主请求退出：只置一个标志，任意线程可调用。
    void request_exit();
    [[nodiscard]] bool exit_requested() const noexcept;

   private:
    /// Owns the runtime's services. Declared first so it is destroyed last.
    std::unique_ptr<RuntimeContext> context_;
    Kernel::KernelContext* kernel_{nullptr};
    bool initialized_ = false;
    bool running_ = false;
    bool started_threads_ = false;
    bool exit_requested_ = false;
};

}  // namespace Corona
