#pragma once

// ============================================================================
// CoronaEngine C++ scene SDK API (tree-internal).
//
// This header is the source-level C++ SDK used inside the repository and by the
// full-host build; it is not installed and is not part of the shared C ABI.
// External consumers use the pure C header include/CoronaEngineC.h.
//
// Everything reachable from here is the scene SDK surface: the process-wide
// engine, scenes, actors, cameras and the value types they exchange. No engine-internal
// header and no third-party dependency other than ktm is exposed.
// ============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ktm/ktm.h>

// ----------------------------------------------------------------------------
// status
// ----------------------------------------------------------------------------

namespace Corona::Sdk {

/// Every operation that can fail reports one of these. There is no exception, no bool and no
/// log-only failure path: the caller always gets a status it can branch on.
enum class Status : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    WrongThread,
    StaleHandle,
    NotFound,
    Unsupported,
    IoError,
    OutOfMemory,
    ShuttingDown,
    Internal,
    /// 依赖的异步资源尚未就绪（例如模型还在导入）；稍后重试。
    NotReady,
};

[[nodiscard]] const char* to_string(Status status) noexcept;

/// Either a value or a status, never both. `value()` on a failed result is the caller's bug,
/// which is why the convenient accessor is `value_or`.
template <class T>
class Result {
   public:
    Result(T value) : value_(std::move(value)), status_(Status::Ok) {}
    Result(Status status) : value_{}, status_(status) {}

    [[nodiscard]] explicit operator bool() const noexcept { return status_ == Status::Ok; }
    [[nodiscard]] Status status() const noexcept { return status_; }

    [[nodiscard]] T& value() & { return value_; }
    [[nodiscard]] const T& value() const& { return value_; }
    [[nodiscard]] T&& value() && { return std::move(value_); }

    [[nodiscard]] T value_or(T fallback) const {
        return status_ == Status::Ok ? value_ : std::move(fallback);
    }

   private:
    T value_{};
    Status status_ = Status::Internal;
};

}  // namespace Corona::Sdk

// ----------------------------------------------------------------------------
// types
// ----------------------------------------------------------------------------

namespace Corona::Sdk {

// ============================================================================
// Handles
// ============================================================================

/// Every struct carries one of these first so a newer caller can talk to an older library.
struct CoronaHeader {
    std::uint32_t size{0};
    std::uint32_t version{0};
};

inline constexpr std::uint32_t kStructVersion = 1;

/// 64-bit, generation over index. A destroyed entity's id keeps its index but loses its
/// generation, so a stale handle can be told apart from a live one.
/// 已导入模型的句柄（异步导入，见 Scene::import_model）。0 表示无效。
struct ModelId {
    std::uint64_t bits{0};
};

struct ActorId {
    std::uint64_t bits{0};
};
struct CameraId {
    std::uint64_t bits{0};
};
struct SoundId {
    std::uint64_t bits{0};
};
struct ScreenshotId {
    std::uint64_t bits{0};
};

using TriggerId = std::uint64_t;

/// One edge of an engine trigger volume. ``target`` is the trigger actor's guid.
struct TriggerEvent {
    TriggerId id{0};
    std::string name;
    std::string target;
    bool entered{false};
};

[[nodiscard]] constexpr std::uint64_t make_handle(std::uint32_t index,
                                                  std::uint32_t generation) noexcept {
    return (static_cast<std::uint64_t>(generation) << 32) | index;
}
[[nodiscard]] constexpr std::uint32_t handle_index(ActorId id) noexcept {
    return static_cast<std::uint32_t>(id.bits & 0xffffffffu);
}
[[nodiscard]] constexpr std::uint32_t handle_generation(ActorId id) noexcept {
    return static_cast<std::uint32_t>(id.bits >> 32);
}
[[nodiscard]] constexpr bool is_valid(ActorId id) noexcept { return id.bits != 0; }

// ============================================================================
// Math
// ============================================================================

/// Radians, applied X then Y then Z (`qz * qy * qx`), matching the engine's transform math.
/// Naming the type is the point: the old API's bare three floats left the unit and order
/// undocumented.
struct EulerRadians {
    float pitch{0.0f};
    float yaw{0.0f};
    float roll{0.0f};
};

struct Color4 {
    float r{1.0f}, g{1.0f}, b{1.0f}, a{1.0f};
};

struct Transform {
    ktm::fvec3 position;
    EulerRadians rotation;
    ktm::fvec3 scale{1.0f, 1.0f, 1.0f};
};

struct Aabb {
    ktm::fvec3 min;
    ktm::fvec3 max;
};

// ============================================================================
// Scene data
// ============================================================================

/// 场景内 actor 的资产状态汇总（见 Scene::assets）。
struct AssetSummary {
    std::uint32_t ready{0};
    std::uint32_t loading{0};   ///< Queued + Loading
    std::uint32_t failed{0};
};

enum class AssetState : std::uint32_t { Queued, Loading, Ready, Failed };
enum class BodyType : std::uint32_t { Static, Dynamic, Phantom, Kinematic };

struct GeometryDesc {
    CoronaHeader header;
    std::string model;              ///< empty means an entity with no model
    /// 非 0 时复用 Scene::import_model 的句柄，`model` 被忽略。
    std::uint64_t model_id{0};
    std::uint32_t import_flags{0};  ///< ModelImportOptions::cache_key()
    float scale{1.0f};
};

/// One sparse edit over a model's own materials. Locate by `index` when set, otherwise by
/// `name` (`"*"` matches every material). Omitted fields inherit the model.
struct MaterialOverride {
    std::string name{"*"};
    std::optional<std::uint32_t> index;
    std::optional<Color4> base_color;
    std::optional<ktm::fvec3> emissive;
    std::optional<ktm::fvec3> specular_color;
    std::optional<float> metallic;
    std::optional<float> roughness;
    std::optional<float> ior;
    std::optional<float> specular_factor;
    std::optional<float> normal_scale;
    std::optional<float> occlusion_strength;
    std::optional<float> clearcoat;
    std::optional<float> clearcoat_roughness;
    std::optional<float> transmission;
    std::optional<float> anisotropic;
    std::optional<bool> unlit;
    std::optional<bool> double_sided;
};

/// One stored override with omitted fields filled by SDK defaults. This is not
/// the resolved per-mesh shader state (model factors, textures and other edits
/// are applied by the renderer). Use MaterialOverride to inspect inheritance.
struct MaterialState {
    std::string name;
    Color4 base_color;
    ktm::fvec3 emissive;
    ktm::fvec3 specular_color;
    float metallic{0.0f};
    float roughness{0.5f};
    float ior{1.5f};
    float specular_factor{1.0f};
    float normal_scale{1.0f};
    float occlusion_strength{1.0f};
    float clearcoat{0.0f};
    float clearcoat_roughness{0.0f};
    float transmission{0.0f};
    float anisotropic{0.0f};
    bool unlit{false};
    bool double_sided{false};
};

struct MechanicsDesc {
    CoronaHeader header;
    BodyType body{BodyType::Dynamic};
    float mass{1.0f};
    float restitution{0.8f};
    float damping{0.99f};
    std::array<bool, 3> lock_linear{};
    std::array<bool, 3> lock_angular{};
};

/// Runtime mechanics parameters. Unlike the create-time `MechanicsDesc` this has no header: it
/// is a value snapshot, not a versioned wire struct.
struct MechanicsState {
    BodyType body{BodyType::Dynamic};
    float mass{1.0f};
    float restitution{0.8f};
    float damping{0.99f};
    std::array<bool, 3> lock_linear{};
    std::array<bool, 3> lock_angular{};
};

/// One character-movement step. `velocity` is world-space (the engine walks the mesh directly);
/// `dt` must be in (0, 0.05]. The step is queued and completes asynchronously.
struct MoveInput {
    ktm::fvec3 velocity;
    float dt{1.0f / 60.0f};
    bool jump{false};
    bool turn{false};
    float facing{0.0f};
};

/// Result of the most recently completed move step for an actor.
struct MoveState {
    bool valid{false};
    // A move request is queued or running; position/status describe the last
    // completed step. Rejected duplicate requests do not overwrite either.
    bool in_flight{false};
    Status status{Status::NotReady};
    ktm::fvec3 position;
    ktm::fvec3 normal;
    ktm::fvec3 rotation;
    bool grounded{false};
    bool ceiling{false};
    bool collided{false};
};

/// Rendering choices for one camera. `render_mode`: path_tracing / restir / ssat /
/// progressive_path_tracing / svgf; `denoiser`: scene / svgf / reblur / relax.
struct VisionSettings {
    std::string render_mode{"path_tracing"};
    std::string denoiser{"scene"};
    bool denoise{false};
};

struct Pose {
    ktm::fvec3 position;
    ktm::fvec3 forward{0.0f, 0.0f, 1.0f};
    ktm::fvec3 world_up{0.0f, 1.0f, 0.0f};
    float fov{45.0f};
};

struct View {
    bool open{false};
    int width{960};
    int height{540};
};

/// `aspect` is not stored: it follows from View's width and height, so there is one source.
struct Projection {
    float near_plane{0.1f};
    float far_plane{1000.0f};
    bool mirrored{false};
};

struct CameraDesc {
    CoronaHeader header;
    Pose pose;
    View view;
    Projection projection;
};

struct MaterialTexture {
    std::string path;
    std::string encoding{"srgb"};  ///< "srgb" or "linear"
    std::optional<std::uint64_t> resource_id;
    std::array<float, 9> uv{1, 0, 0, 0, 1, 0, 0, 0, 1};  ///< Row-major affine UV transform
    std::string wrap{"repeat"};      ///< repeat, clamp, mirror or black
    std::string filter{"bilinear"};  ///< bilinear or nearest
};

struct MaterialSlot {
    std::optional<ktm::fvec3> constant;
    std::optional<MaterialTexture> texture;
    bool texture_sqrt{false};
};

struct PrincipledDesc {
    std::string material{"*"};
    std::optional<std::uint32_t> index;
    MaterialSlot base_color;
    MaterialSlot roughness;
    MaterialSlot metallic;
    MaterialSlot transmission;
    MaterialSlot coat;
    MaterialSlot coat_roughness;
    std::optional<MaterialTexture> normal;
    std::optional<MaterialSlot> emission;
    bool two_sided{false};
};

struct ActorDesc {
    CoronaHeader header;
    std::string name;
    std::string guid;  ///< stable identity; empty lets the SDK mint one
    Transform transform;
    bool visible{true};
    std::optional<GeometryDesc> geometry;
    std::vector<MaterialOverride> materials;
    std::optional<MechanicsDesc> mechanics;
    std::optional<PrincipledDesc> appearance;
};

struct SceneDesc {
    CoronaHeader header;
    std::string name;
};

struct EnvironmentDesc {
    CoronaHeader header;
    ktm::fvec3 sun_direction{0.0f, 1.0f, 0.0f};
    // 默认给一套白天环境：路径追踪下 10/20 几乎全黑，编辑器和消费方都看不见东西。
    float sun_intensity{200.0f};
    float sky_intensity{300.0f};
    ktm::fvec3 gravity{0.0f, -9.8f, 0.0f};
    float floor_y{0.0f};
    float floor_restitution{0.6f};
    float fixed_dt{1.0f / 60.0f};
};

using EnvironmentState = EnvironmentDesc;

/// Scene-level audio by default; set `source` to an actor for 3D positional playback.
struct SoundDesc {
    CoronaHeader header;
    std::string path;
    float volume{1.0f};
    bool loop{false};
    /// 0 = non-spatial scene sound; a live actor id binds the sound to that actor's transform.
    ActorId source{};
};

/// One offscreen capture. `camera` 0 = the scene's active camera. `render_frames` > 0 asks the
/// vision path for fixed-frame capture; 0 keeps the normal next-frame screenshot.
struct ScreenshotDesc {
    CoronaHeader header;
    std::string path;
    CameraId camera{};
    unsigned render_frames{0};
    unsigned warmup_frames{0};
    std::string timings_path;
};

/// Poll result for an asynchronous capture. `done == false` means the optics thread has not
/// answered yet; `ok` is only meaningful once done is true.
struct ScreenshotState {
    bool done{false};
    bool ok{false};
    Status status{Status::NotReady};
    std::string path;
};

// ============================================================================
// Actor animation
// ============================================================================

/// One clip the imported model exposes. `id` is the stable handle to play; `name` is the
/// authored name and may repeat across clips.
struct AnimationClipInfo {
    std::string id;
    std::string name;
    double duration_seconds{0.0};
};

/// Snapshot of one actor's animation player. `load_status` is "none" when the actor has no
/// player (no geometry), "loading" before the first clip is bound, then "ready" or "error".
struct AnimationState {
    std::vector<AnimationClipInfo> clips;
    std::string current_clip;   ///< empty before the first clip is ready
    std::string target_clip;    ///< non-empty while a blended switch is in flight
    double time_seconds{0.0};
    float transition_weight{0.0f};
    double speed_scale{1.0};
    bool paused{false};
    bool loop{true};
    bool finished{false};
    std::string load_status;    ///< "none" | "loading" | "ready" | "error"
    std::string load_error;
};

// ============================================================================
// World
// ============================================================================

// The SDK defaults to the scene set. Native UI and HTML are independently selectable
// when their respective host providers are registered.
inline constexpr std::uint32_t kSystemGeometry = 1u << 0;
inline constexpr std::uint32_t kSystemMechanics = 1u << 1;
inline constexpr std::uint32_t kSystemOptics = 1u << 2;
inline constexpr std::uint32_t kSystemDisplay = 1u << 3;
inline constexpr std::uint32_t kSystemAcoustics = 1u << 4;
inline constexpr std::uint32_t kSystemScript = 1u << 5;  ///< embedded Python (main.run / loop)
inline constexpr std::uint32_t kSystemNetwork = 1u << 6;
inline constexpr std::uint32_t kSystemUi = 1u << 7;    ///< SDL window and input routing
inline constexpr std::uint32_t kSystemHtml = 1u << 8;  ///< Offscreen HTML service

inline constexpr std::uint32_t kSystemsScene =
    kSystemGeometry | kSystemMechanics | kSystemOptics | kSystemAcoustics;

struct EngineDesc {
    CoronaHeader header;
    std::uint32_t systems{kSystemsScene};
    std::uint32_t tick_rate{120};
};

// ============================================================================
// Defaults — every desc starts from one of these so `size/version` is never hand-filled
// ============================================================================

/// Stamp a desc's size/version header. These helpers do NOT reset the struct: the C++ structs
/// carry member initialisers, so a value-initialised desc is already complete, and wiping it here
/// would discard any field set before the call. C callers must zero-initialise first.
void corona_engine_desc_default(EngineDesc* desc) noexcept;
void corona_scene_desc_default(SceneDesc* desc) noexcept;
void corona_actor_desc_default(ActorDesc* desc) noexcept;
void corona_geometry_desc_default(GeometryDesc* desc) noexcept;
void corona_mechanics_desc_default(MechanicsDesc* desc) noexcept;
void corona_camera_desc_default(CameraDesc* desc) noexcept;
void corona_environment_desc_default(EnvironmentDesc* desc) noexcept;
void corona_sound_desc_default(SoundDesc* desc) noexcept;
void corona_screenshot_desc_default(ScreenshotDesc* desc) noexcept;

}  // namespace Corona::Sdk

// ----------------------------------------------------------------------------
// scene
// ----------------------------------------------------------------------------

namespace Corona::Sdk {

class Actor;
class Camera;
class Engine;

/// Identifies one scene inside an engine.
struct SceneId {
    std::uint64_t bits{0};
};

/// SDK edits are reported when accepted, before asynchronous publication.
/// Actor identity is the stable GUID, including after destruction.
struct SceneChange {
    std::uint64_t sequence, revision;
    std::string kind, guid, property, operation_id;
};

struct SceneChanges {
    std::uint64_t sequence{};
    bool reset_required{};
    std::vector<SceneChange> events;
};

/// Set a correlation label for synchronous SDK calls on this thread. Restore the
/// returned value on scope exit. Empty means unattributed. Never used for authorization.
[[nodiscard]] std::string exchange_operation_id(std::string id);

struct SceneProperties {
    std::string name;
    bool enabled{};
    bool simulation{};
};

struct ActorSnapshot {
    std::string guid;
    std::string name;
    std::string model_path;
    bool visible{};
    Transform transform;
    std::vector<MaterialOverride> materials;
    std::optional<MechanicsState> mechanics;
};

struct SceneCameraSnapshot {
    std::uint64_t id{};
    Pose pose;
    View view;
    Projection projection;
    VisionSettings vision;
};

struct SceneSnapshot {
    SceneProperties scene;
    EnvironmentState environment;
    std::optional<std::uint64_t> active_camera;
    std::vector<ActorSnapshot> actors;
    std::vector<SceneCameraSnapshot> cameras;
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

    /// Detached editable state, including pending writes. Camera ids are CameraId::bits.
    [[nodiscard]] std::optional<SceneSnapshot> snapshot() const;

    /// Independent per-scene cursors. Start at zero. On reset_required discard
    /// incremental state and refresh from a snapshot using the returned sequence.
    /// Asset transitions are sampled on read until the first ready/failed state.
    [[nodiscard]] SceneChanges changes_since(std::uint64_t sequence) const;

    /// Internal engine identity for the C ABI adapter; 0 for an empty or destroyed scene.
    /// This is not part of the stable C ABI and must not be exposed through the public header.
    [[nodiscard]] std::uint64_t internal_id() const;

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
    /// Import the archive's directional lights and environment layers in the same update.
    /// Empty text preserves the current lights. Empty arrays restore the editor lighting.
    Status set_environment(const EnvironmentDesc& environment, const std::string& authored_lighting);
    [[nodiscard]] EnvironmentState environment() const;
    /// Imported environment layers or directional lights override procedural sun/sky controls.
    [[nodiscard]] bool has_authored_lighting() const;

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

// ----------------------------------------------------------------------------
// actor
// ----------------------------------------------------------------------------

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

// ----------------------------------------------------------------------------
// camera
// ----------------------------------------------------------------------------

namespace Corona::Sdk {

/// One camera in a scene: a pose, a viewport rectangle, a projection and the vision/denoiser
/// selection. A camera describes where the eye is and how the frame is produced.
class Camera {
   public:
    Camera() = default;
    explicit operator bool() const;

    [[nodiscard]] CameraId id() const;

    [[nodiscard]] Pose pose() const;
    Status set_pose(const Pose& pose);

    [[nodiscard]] View view() const;
    Status set_view(const View& view);

    [[nodiscard]] Projection projection() const;
    Status set_projection(const Projection& projection);

    /// Vision/denoiser selection. Writes go through the camera state command queue and land on
    /// the optics tick; reads come from the published camera snapshot.
    Status set_vision(const VisionSettings& settings);
    /// Optional per-camera JSON overrides. An empty string keeps the previous override,
    /// and "{}" restores the renderer defaults for that family.
    Status set_vision(const VisionSettings& settings, const std::string& restir_settings,
                      const std::string& reblur_settings);
    [[nodiscard]] VisionSettings vision() const;

   private:
    friend class Scene;

    Camera(std::shared_ptr<Scene::Impl> scene, CameraId id);

    std::shared_ptr<Scene::Impl> scene_;
    CameraId id_{};
};

}  // namespace Corona::Sdk

// ----------------------------------------------------------------------------
// engine
// ----------------------------------------------------------------------------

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
    /// With a systems DAG assembled (the normal case for scene systems), this waits for one engine
    /// frame boundary to pass, so a write issued before the call has landed. A runtime assembled
    /// without any DAG systems has no shared boundary: this then only paces the host and does not
    /// wait for a frame.
    void tick(double delta_seconds);

    /// Poll host work and system exit events without waiting for a scene
    /// boundary or pacing the caller. Use in place of tick() in a live UI
    /// host. This does not guarantee that earlier scene writes have landed.
    void poll_host();

    /// Pump the native UI frame once. Only the thread that called `initialize()` may call
    /// this: the UI stack is bound to that thread, and pumping from elsewhere is refused with a
    /// log line. Returns false without a native UI, even if this call services a host-driven
    /// HTML loop. Windows runs HTML on its own thread.
    bool pump_ui();

    /// Wait for queued scene writes and a published snapshot covering the transform
    /// edits submitted before the call. Does not drive rendering or wait for GPU output.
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
