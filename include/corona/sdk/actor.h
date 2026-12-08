#pragma once

#include <corona/sdk/scene.h>

#include <cstdint>
#include <span>
#include <vector>
#include <string>

namespace Corona::Sdk {

/// One entity in a scene. The proxy keeps the scene alive; every call re-reads the live record,
/// so a destroyed actor answers false instead of touching freed memory.
class Actor {
   public:
    Actor() = default;
    explicit operator bool() const;

    [[nodiscard]] ActorId id() const;
    [[nodiscard]] std::string name() const;

    /// 重命名（纯 SDK 侧元数据，不经过引擎命令）。
    Status set_name(std::string_view name);
    [[nodiscard]] std::string guid() const;

    // ---- transform -----------------------------------------------------------------
    [[nodiscard]] Transform transform() const;
    Status set_transform(const Transform& transform);
    [[nodiscard]] ktm::fmat4x4 matrix() const;
    Status set_matrix(const ktm::fmat4x4& matrix);

    // ---- render switch -------------------------------------------------------------
    [[nodiscard]] bool visible() const;
    Status set_visible(bool visible);

    // ---- materials -----------------------------------------------------------------
    // One sparse edit over the model's own materials: locate by index, otherwise by name.
    // Omitted fields inherit; the engine publishes the whole list in one command.
    [[nodiscard]] std::uint32_t material_count() const;
    [[nodiscard]] MaterialState material(std::uint32_t index) const;
    [[nodiscard]] std::vector<MaterialOverride> material_overrides() const;
    Status set_material_overrides(std::span<const MaterialOverride> overrides);

    // ---- queries -------------------------------------------------------------------
    [[nodiscard]] Aabb bounds() const;
    [[nodiscard]] AssetState asset_state() const;

    // ---- mechanics -----------------------------------------------------------------
    // Runtime body parameters. `mechanics()` reads the published snapshot (plus any pending
    // edit); `set_mechanics()` writes through the mechanics command channel and lands on the
    // next mechanics tick. An actor created without `ActorDesc::mechanics` reports the defaults
    // and returns NotFound from the setter.
    [[nodiscard]] MechanicsState mechanics() const;
    Status set_mechanics(const MechanicsState& state);

    // ---- animation -----------------------------------------------------------------
    // Playback control over the model's embedded clips. The player is polled by the engine's
    // mechanics tick, so a write lands on the next frame; reads answer from the same snapshot
    // the engine uses and never wait for the DAG. `play_animation` accepts the clip `id` first
    // and falls back to a unique `name`; it reports `NotReady` while the clip is still importing.
    [[nodiscard]] AnimationState animation_state() const;
    Status play_animation(std::string_view clip, float blend_seconds = 0.2f);
    Status pause_animation(bool paused);

   private:
    friend class Scene;

    Actor(std::shared_ptr<Scene::Impl> scene, ActorId id);

    std::shared_ptr<Scene::Impl> scene_;
    ActorId id_{};
};

}  // namespace Corona::Sdk