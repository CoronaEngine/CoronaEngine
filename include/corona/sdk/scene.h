#pragma once

#include <corona/sdk/status.h>
#include <corona/sdk/types.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Corona::Sdk {

class Actor;
class Camera;
class Engine;

/// Identifies one scene inside an engine.
struct SceneId {
    std::uint64_t bits{0};
};

/// A scene holds the actors and cameras the host builds. Proxies are cheap values: they are
/// `{engine, scene}` plus an index, and a destroyed scene makes every proxy read as false.
class Scene {
   public:
    Scene() = default;
    explicit operator bool() const noexcept;

    [[nodiscard]] std::string name() const;

    /// Bumped by every mutation that landed. `revision()` before and after a multi-object read
    /// answers "did anything change under me".
    [[nodiscard]] std::uint64_t revision() const;

    // ---- entities -------------------------------------------------------------------
    Result<Actor> create_actor(const ActorDesc& desc);
    Status destroy_actor(Actor actor);
    [[nodiscard]] Actor actor(ActorId id) const;
    [[nodiscard]] Actor actor_by_guid(std::string_view guid) const;
    [[nodiscard]] std::vector<Actor> actors() const;
    [[nodiscard]] std::size_t actor_count() const;

    // ---- cameras --------------------------------------------------------------------
    Result<Camera> create_camera(const CameraDesc& desc);
    Status destroy_camera(Camera camera);
    [[nodiscard]] Camera camera(CameraId id) const;
    [[nodiscard]] std::size_t camera_count() const;

    // ---- scene-wide ----------------------------------------------------------------
    Status set_environment(const EnvironmentDesc& environment);
    [[nodiscard]] EnvironmentState environment() const;
    [[nodiscard]] Aabb bounds() const;

    // ---- scene audio ----------------------------------------------------------------
    // Scene-level: no position, so no spatialisation. A handle lives until the playback stops.
    Result<SoundId> play_sound(const SoundDesc& sound);
    Status stop_sound(SoundId sound);
    Status set_sound_volume(SoundId sound, float volume);
    [[nodiscard]] std::uint32_t sound_count() const;

   private:
    friend class Engine;
    friend class Actor;
    friend class Camera;

    struct Impl;
    explicit Scene(std::shared_ptr<Impl> impl);

    std::shared_ptr<Impl> impl_;
};

}  // namespace Corona::Sdk
