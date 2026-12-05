#pragma once

#include <corona/sdk/scene.h>
#include <corona/sdk/status.h>
#include <corona/sdk/types.h>

#include <cstdint>
#include <memory>

namespace Corona::Sdk {

class Scene;

/// The engine, from the consumer's point of view: initialize, tick, shut down.
///
/// There is one engine per process - `instance()` hands out the only one. Several worlds at once
/// are several scenes, not several engines. `tick()` is thread-independent: it steps the engine
/// and can run on any single thread (concurrent calls are serialized). The UI frame is a separate
/// entry, `pump_ui()`, which only the thread that called `initialize()` may run because SDL/CEF
/// are bound to it. Writes land at the next `tick()`. Reads never wait for the DAG: engine state
/// comes from published snapshots and the SDK's own bookkeeping is serialized by a per-scene
/// mutex, so `Scene` / `Actor` / `Camera` calls may come from any thread. `shutdown()` runs on the
/// owner thread, after the frame loop exits.
class Engine {
   public:
    /// The process-wide engine. Valid from the first call; inert until `initialize()`.
    static Engine& instance();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    Engine(Engine&&) = delete;
    Engine& operator=(Engine&&) = delete;

    /// Assemble the runtime described by `desc`. Calling it again on an initialized engine is a
    /// no-op that returns Ok.
    Status initialize(const EngineDesc& desc = {});

    /// Tear the runtime down. The instance stays valid but inert.
    ///
    /// Re-initializing in the same process is not supported: the GPU stack (Vision/Horizon) does
    /// not survive a second device creation after the first runtime was torn down. A later
    /// `initialize()` reports `Status::Unsupported` instead of trying; a host that needs a fresh
    /// engine starts a new process.
    void shutdown();

    explicit operator bool() const noexcept;

    /// Advance one frame. `delta_seconds` is the host's pacing hint.
    ///
    /// With the systems DAG assembled (the normal case), this waits for one engine frame boundary
    /// to pass, so a write issued before the call has landed. The legacy per-system-thread path
    /// (`CORONA_SYSTEMS_DAG=0` or a DAG assembly failure) has no shared boundary: this then only
    /// paces the host and does not wait for a frame.
    void tick(double delta_seconds);

    /// Pump the UI frame (SDL/CEF) once. Only the thread that called `initialize()` may call
    /// this: the UI stack is bound to that thread, and pumping from elsewhere is refused with a
    /// log line. A scene-only assembly has no UI and returns false. Hosts with a UI call this on
    /// their UI thread every frame, next to `tick()`.
    bool pump_ui();

    /// Settle pending writes without advancing a frame.
    Status flush();

    /// Ask the host loop to stop after the current frame. Only sets a flag, so a signal handler
    /// or any other thread may call it. The engine's own exit sources - a system raising a
    /// shutdown event, the UI window closing - are folded into `should_exit()`.
    void request_exit();

    /// True once the engine has asked to stop: through `request_exit()`, a system's shutdown
    /// event, or the UI window closing. An inert engine reports true, so a host loop written as
    /// `while (!engine.should_exit())` exits instead of spinning on a no-op `tick()`.
    [[nodiscard]] bool should_exit() const;


    // ---- scenes --------------------------------------------------------------------
    Result<Scene> create_scene(const SceneDesc& desc = {});
    Status destroy_scene(Scene scene);
    [[nodiscard]] std::vector<Scene> scenes() const;

   private:
    Engine();
    ~Engine();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace Corona::Sdk