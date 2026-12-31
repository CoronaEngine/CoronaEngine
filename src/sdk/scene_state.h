#pragma once

// Internal scene state. Not installed, not included from any public header.
//
// The scene keeps handles, not objects: every entity lives in the engine's ECS, and writes go
// through the single-writer command channels.

#include <CoronaEngine.h>
#include <kernel/state.h>

#include <cstdint>
#include <deque>
#include <concurrency/dispatch.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Corona::Sdk::detail {

/// The mesh-move completion runs on the mechanics thread; the record can die before it lands,
/// so the cell is shared and the actor keeps a reference for `move_state()`.
struct MoveStateCell {
    std::mutex mutex;
    Corona::Sdk::MoveState state;
};

struct ActorRecord {
    // Bundle creation can finish before the first mechanics snapshot is published.
    std::optional<MechanicsState> initial_mechanics;
    std::uintptr_t model_resource_handle = 0;
    std::uint64_t model_uid = 0;   ///< 复用的模型句柄（0 = 走路径导入）
    std::string model_path;        ///< 创建时的模型路径（供编辑器保存工程）
    std::uintptr_t transform_handle = 0;
    std::uintptr_t geometry_handle = 0;
    /// 0 unless the actor asked for a body (`ActorDesc::mechanics`). Linked into the actor's
    /// profile so Geometry/Mechanics can find it; the device is owned by the same destruction
    /// path as the other component entities.
    std::uintptr_t mechanics_handle = 0;
    /// Every actor owns one acoustics device (linked through its profile) so a sound can be
    /// bound to its transform without creating entities at playback time.
    std::uintptr_t acoustics_handle = 0;
    std::uintptr_t optics_handle = 0;
    std::uintptr_t actor_handle = 0;
    std::uintptr_t profile_handle = 0;
    std::shared_ptr<MoveStateCell> move_state;
    std::vector<Corona::Sdk::MaterialOverride> materials;
    std::string name;
    std::string guid;
    bool visible = true;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct ModelRecord {
    std::uint64_t uid = 0;
    std::uint32_t references = 0;   ///< 句柄 + 使用它的 actor
    std::string path;               ///< 导入时的规范化路径
};

struct SoundRecord {
    std::uint64_t resource_id = 0;
    float volume = 1.0f;
    std::uintptr_t acoustics_handle = 0;  ///< 0 = non-spatial; else the actor's audio device
    std::uint32_t generation = 1;
    bool alive = false;
};

struct TriggerRecord {
    Corona::Sdk::TriggerId id = 0;
    std::string name;
    Corona::Sdk::ActorId target{};
    float radius = 0.0f;
    bool inside = false;
};

struct ScreenshotRecord {
    std::string path;
    Dispatch::Reply<bool> capture;
    bool done = false;
    bool ok = false;
    std::uint32_t generation = 1;
};

struct CameraRecord {
    std::uintptr_t handle = 0;
    // The engine keeps the clip range as a local mirror on the owner side, not in the slot, so
    // the SDK mirrors it the same way.
    Corona::Sdk::Projection projection;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct SceneState {
    /// Guards every field below. Recursive because public entry points call each other
    /// (`actor_by_guid` -> `actor`, `bounds` -> `actors`); no lock is ever held across a call
    /// that waits for the DAG (the blocking `request_create_*` happens outside it).
    mutable std::recursive_mutex mutex;
    std::uintptr_t scene_handle = 0;
    std::uintptr_t environment_handle = 0;
    // Writes are queued and land on the next tick. The SDK keeps these mirrors so reads answer
    // from its own state instead of the registry: the seeded values match SceneDevice defaults
    // (`enabled = true`, `simulation_enabled = false`, no active camera).
    bool enabled{true};
    bool simulation_enabled{false};
    std::uintptr_t active_camera{0};
    std::vector<std::unique_ptr<ActorRecord>> actors;    ///< index 0 is ActorId index 1
    std::vector<std::unique_ptr<CameraRecord>> cameras;  ///< index 0 is CameraId index 1
    std::vector<std::unique_ptr<SoundRecord>> sounds;    ///< index 0 is SoundId index 1
    std::vector<std::unique_ptr<TriggerRecord>> triggers;
    Corona::Sdk::TriggerId next_trigger_id = 1;
    std::vector<std::unique_ptr<ScreenshotRecord>> screenshots;
    std::unordered_map<std::uint64_t, ModelRecord> models;
    std::unordered_map<std::string, std::uint64_t> by_guid;
    std::string name;
    std::uint64_t revision = 1;
    std::uint64_t change_sequence = 0;
    std::deque<SceneChange> changes;
    std::unordered_map<std::uint64_t, AssetState> loading_assets;
    bool alive = true;
};

void pin_scene(Kernel::State::ReadScope& scope, const std::shared_ptr<SceneState>& scene);

// Every SDK entry point participates, even when a projection starts with a
// camera or a single property and never enumerates actors.
class SceneGuard {
    std::lock_guard<std::recursive_mutex> lock_;

   public:
    template<class T>
    explicit SceneGuard(const std::shared_ptr<T>& scene) : lock_(scene->mutex) {
        if (auto* scope = Kernel::State::ReadScope::current()) pin_scene(*scope, scene);
    }
};

/// Caller holds the scene lock. Retires only the actor bundles owned by this scene.
void release_scene_actors(SceneState& scene);

// Caller holds the scene lock. Camera changes invalidate the active view, without an actor GUID.
void changed(SceneState& state, const char* kind, const std::string& guid,
             const char* property = "", bool attributed = true) noexcept;

}  // namespace Corona::Sdk::detail

namespace Corona::Sdk {

struct Scene::Impl final : detail::SceneState {};

}  // namespace Corona::Sdk
