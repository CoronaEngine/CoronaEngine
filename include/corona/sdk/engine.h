#pragma once

#include <corona/sdk/scene.h>
#include <corona/sdk/status.h>
#include <corona/sdk/types.h>

#include <cstdint>
#include <memory>

namespace Corona::Sdk {

class Scene;

/// A runtime the host already initialized. The SDK borrows it instead of owning one, which is
/// how the engine re-embeds the SDK later without handing over its lifecycle.
struct EngineAttachment {
    void* runtime{nullptr};
};

/// The engine, from the consumer's point of view: initialize, tick, shut down.
///
/// `tick()` must be called from the thread that created (or attached) the engine. Writes made
/// from any thread land at the next `tick()`; reads never block.
class Engine {
   public:
    /// An empty engine: every call is a no-op until it is assigned one from `create()`.
    Engine();
    explicit operator bool() const noexcept;

    static Result<Engine> create(const EngineDesc& desc = {});

    /// Borrow an already initialized runtime. The SDK does not start, stop or destroy it.
    static Result<Engine> attach(const EngineAttachment& attachment);

    ~Engine();

    Engine(Engine&&) noexcept;
    Engine& operator=(Engine&&) noexcept;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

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
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace Corona::Sdk
