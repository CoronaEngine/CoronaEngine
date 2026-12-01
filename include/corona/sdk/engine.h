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
/// are several scenes, not several engines. `tick()` must be called from the thread that called
/// `initialize()`; writes made from any thread land at the next `tick()`; reads never block.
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

    /// Tear the runtime down. The instance stays valid but inert; `initialize()` may be called
    /// again afterwards.
    void shutdown();

    explicit operator bool() const noexcept;

    /// Advance one frame. `delta_seconds` is the host's pacing hint.
    void tick(double delta_seconds);

    /// Settle pending writes without advancing a frame.
    Status flush();

    /// Bitmask of the system families this engine actually assembled.
    [[nodiscard]] std::uint64_t capabilities() const;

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
