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
    /// Model path captured when the actor was created (empty for model-less actors).
    [[nodiscard]] std::string model_path() const;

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
    // Count/index refer to override rows, not mesh materials. material() expands
    // one row with SDK defaults; it does not query the resolved GPU material.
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
    [[nodiscard]] bool has_body() const;
    Status set_mechanics(const MechanicsState& state);

    // ---- character movement / IK ----------------------------------------------------
    // `move` queues one world-space step against the scene's active camera and the current GPU
    // collision mesh; `move_state` returns the last completed step. Both need a body and a
    // skinned/loaded mesh to actually move (reported as NotReady otherwise).
    Status move(const MoveInput& input);
    [[nodiscard]] MoveState move_state() const;

    // FootPlant chains are edits to the GeometryDevice's IK list and land on the next geometry
    // tick. The bone must exist uniquely in the model skeleton and be a non-root leaf.
    Status set_foot_plant(std::string_view bone, int chain_length = 3,
                          float damping = 0.88f, float weight_decay = 0.8f);
    Status clear_foot_plant(std::string_view bone);

    // ---- animation -----------------------------------------------------------------
    // Playback control over the model's embedded clips. The player is polled by the engine's
    // mechanics tick, so a write lands on the next frame; reads answer from the same snapshot
    // the engine uses and never wait for the DAG. `play_animation` accepts the clip `id` first
    // and falls back to a unique `name`; it reports `NotReady` while the clip is still importing.
    [[nodiscard]] AnimationState animation_state() const;
    Status play_animation(std::string_view clip, float blend_seconds = 0.2f);
    Status pause_animation(bool paused);
    Status stop_animation();
    Status set_animation_speed(float speed);
    Status set_animation_loop(bool loop);

   private:
    friend class Scene;

    Actor(std::shared_ptr<Scene::Impl> scene, ActorId id);

    std::shared_ptr<Scene::Impl> scene_;
    ActorId id_{};
};

}  // namespace Corona::Sdk
