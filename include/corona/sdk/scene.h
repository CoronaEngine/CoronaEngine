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
    explicit operator bool() const;

    [[nodiscard]] std::string name() const;

    /// 重命名（纯 SDK 侧元数据）。
    Status set_name(std::string_view name);

    /// Bumped by every mutation that landed. `revision()` before and after a multi-object read
    /// answers "did anything change under me".
    [[nodiscard]] std::uint64_t revision() const;

    // ---- entities -------------------------------------------------------------------
    Result<Actor> create_actor(const ActorDesc& desc);

    /// 异步导入模型；立即返回句柄，用 model_state() 轮询进度。同路径同参数命中缓存。
    /// 导入期间资源被钉住（不会被 LRU 逐出），release_model() 释放。
    Result<ModelId> import_model(std::string_view path, const GeometryDesc& desc = {});
    [[nodiscard]] AssetState model_state(ModelId model) const;
    Status release_model(ModelId model);
    Status destroy_actor(Actor actor);
    [[nodiscard]] Actor actor(ActorId id) const;
    [[nodiscard]] Actor actor_by_guid(std::string_view guid) const;
    // ---- trigger volumes -------------------------------------------------------------
    /// A trigger is attached to a target actor and uses its transform position plus radius.
    /// ``poll_triggers`` returns only enter/exit edges for the observer.
    Result<TriggerId> create_trigger(const Actor& target, float radius, std::string name);
    Status destroy_trigger(TriggerId id);
    [[nodiscard]] std::vector<TriggerEvent> poll_triggers(const Actor& observer);

    [[nodiscard]] std::vector<Actor> actors() const;
    [[nodiscard]] std::size_t actor_count() const;

    // ---- cameras --------------------------------------------------------------------
    Result<Camera> create_camera(const CameraDesc& desc);
    Status destroy_camera(Camera camera);
    [[nodiscard]] Camera camera(CameraId id) const;
    [[nodiscard]] std::size_t camera_count() const;

    /// 枚举场景里的所有相机（包括没有设为 active 的）。
    [[nodiscard]] std::vector<Camera> cameras() const;

    // ---- scene-wide ----------------------------------------------------------------
    Status set_environment(const EnvironmentDesc& environment);
    [[nodiscard]] EnvironmentState environment() const;

    /// 暂停/恢复该场景（渲染与模拟一起）。写入在下一次 tick() 落地。
    Status set_enabled(bool enabled);
    [[nodiscard]] bool enabled() const;

    /// 只开关物理模拟，渲染不受影响。
    Status set_simulation_enabled(bool enabled);
    [[nodiscard]] bool simulation_enabled() const;

    /// 该场景用于渲染/查询的相机。写入在下一次 tick() 落地。
    Status set_active_camera(Camera camera);
    [[nodiscard]] Camera active_camera() const;
    [[nodiscard]] Aabb bounds() const;

    /// 场景内所有 actor 的资产状态汇总：ready/loading/failed。
    [[nodiscard]] AssetSummary assets() const;

    // ---- scene audio ----------------------------------------------------------------
    // Without `SoundDesc::source` the sound is scene-level (no position). With it, the sound is
    // spatial and follows that actor's transform. A handle lives until the playback stops.
    Result<SoundId> play_sound(const SoundDesc& sound);
    Status stop_sound(SoundId sound);
    [[nodiscard]] std::uint32_t sound_count() const;

    // ---- screenshots ----------------------------------------------------------------
    // The optics thread captures on a later frame; poll the returned id with screenshot_state.
    Result<ScreenshotId> request_screenshot(const ScreenshotDesc& desc);
    [[nodiscard]] ScreenshotState screenshot_state(ScreenshotId id) const;

   private:
    friend class Engine;
    friend class Actor;
    friend class Camera;

    struct Impl;
    explicit Scene(std::shared_ptr<Impl> impl);

    std::shared_ptr<Impl> impl_;
};

}  // namespace Corona::Sdk