#pragma once

#include <corona/sdk/status.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <ktm/ktm.h>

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
    bool lock_linear[3]{};
    bool lock_angular[3]{};
};

/// Runtime mechanics parameters. Unlike the create-time `MechanicsDesc` this has no header: it
/// is a value snapshot, not a versioned wire struct.
struct MechanicsState {
    BodyType body{BodyType::Dynamic};
    float mass{1.0f};
    float restitution{0.8f};
    float damping{0.99f};
    bool lock_linear[3]{};
    bool lock_angular[3]{};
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



// Which systems the SDK assembles. The scene set is the default; Display, Script, Ui and Network
// stay off until a consumer asks for them, because each one drags a whole platform stack in
// (window + CEF for Ui, the embedded interpreter for Script).
inline constexpr std::uint32_t kSystemGeometry = 1u << 0;
inline constexpr std::uint32_t kSystemMechanics = 1u << 1;
inline constexpr std::uint32_t kSystemOptics = 1u << 2;
inline constexpr std::uint32_t kSystemDisplay = 1u << 3;
inline constexpr std::uint32_t kSystemAcoustics = 1u << 4;
inline constexpr std::uint32_t kSystemScript = 1u << 5;  ///< embedded Python (main.run / loop)
inline constexpr std::uint32_t kSystemNetwork = 1u << 6;
inline constexpr std::uint32_t kSystemUi = 1u << 7;  ///< SDL window, CEF browser, ImGui shell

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
