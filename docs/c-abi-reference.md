# CoronaEngine C ABI Reference and Coverage

This document is installed with the shared scene SDK as
`share/doc/corona-sdk/c-abi-reference.md`. The public header is
`include/CoronaEngineC.h`.

## Contract

All `ce_*` functions with a `ce_status` return use the status codes in
`CoronaEngineC.h`. A successful call returns `CE_OK`; failure returns the most
specific code available and sets the calling thread's `ce_last_error()` text.
Arguments that the header marks as required must be non-null unless a row below
says otherwise. Output pointers marked required may not be null.

Strings are UTF-8 and NUL-terminated. Input strings and input arrays are borrowed
for the duration of the call only. Output text is written into a caller buffer:
pass a null or undersized buffer to receive `CE_BUFFER_TOO_SMALL` and the required
byte count (including the terminator) through `inout_size`. A non-null buffer
with enough room receives the text and `CE_OK`. Strings never point at
engine-owned memory.

Handles are session-local opaque 64-bit values. Zero is invalid. A handle is
invalidated when its owning object is destroyed, and an invalidated or
cross-scene handle returns `CE_NOT_FOUND` (or `CE_INVALID_ARGUMENT` for a zero
handle). Handle values are not serializable and must not cross processes.
Scene, Actor, Camera and Model handles are scene-bound. The sound, screenshot
and trigger handles added later are also scene-bound.

The engine is a process singleton. Call `ce_initialize` once, call `ce_tick` from
one host thread at a time, and call `ce_shutdown` after every other call has
stopped. A process must not reinitialize the engine after shutdown. Initialization
and shutdown are host-thread operations; scene and actor reads may run on other
threads while writes become visible on a later tick. `ce_shutdown` must not race
with any other C ABI call. Asynchronous operations (model import, animation
loading, screenshots, sound playback) report their progress through their own
state functions; do not use `ce_last_error()` for their eventual result.

### Descriptors

Every versioned descriptor begins with `ce_header { uint32_t size; uint32_t
version; }`. Initialize it with the matching `ce_*_default(desc, size)` before
changing any field.

- The default function writes no more than `size` bytes and sets `header.size`
  to the number of bytes it wrote and `header.version` to `CE_STRUCT_VERSION`.
  It fills a complete local value first, so a smaller caller buffer never
  receives bytes beyond its declared size.
- Input readers inspect fields only when `header.size` covers them. A smaller
  descriptor (for example the 96-byte Phase 1 ActorDesc or the 136-byte Phase 2A
  ActorDesc) remains valid; appended fields are treated as absent. Unknown
  trailing fields are ignored.
- `header.version == 0` is invalid. A version greater than
  `CE_STRUCT_VERSION` returns `CE_UNSUPPORTED`.
- ActorDesc `materials`/`material_count` and `has_appearance`/`appearance` are
  appended after the Phase 2A shape. Older libraries ignore them; the C ABI has
  no read-back signal telling a caller that an older library ignored them.
- `ce_actor_desc.materials` points to an array borrowed for the call. The array
  and every name/texture/slot string it references must stay alive for the call.
  `material_count` rows are copied into the Actor's SDK override list.

### Materials and appearance

`ce_actor_material_count()` and material indices refer to the Actor's stored
`MaterialOverride` rows, not to mesh material slots. `ce_actor_material_get()`
returns the expanded `MaterialState` (base color, metallic, roughness, etc.) but
not the name; use `ce_actor_material_name()` for the name.

`ce_actor_material_override_get()` returns the stored optional fields and sets
`out->name` to `NULL`. It does not return engine-owned strings. Use
`ce_actor_material_override_name()` to fetch the name before passing that row to
`ce_actor_set_material_overrides()`; setters require a non-null name. Out-of-range
indices return `CE_NOT_FOUND`.

`ce_material_texture`, `ce_material_slot`, `ce_principled_desc` and
`ce_material_override` are fixed-layout value structs. Only optional fields
whose `has_*` flag is set are validated and converted. If a texture is present,
its path, encoding, wrap and filter must be non-null. Defaults match the C++ SDK:
texture encoding `srgb`, row-major identity UV, wrap `repeat`, filter
`bilinear`; PrincipledDesc material `*`; MaterialOverride name `*`.

### Animation

Animation reads (`ce_actor_animation_state` and the clip/string queries) return
the SDK's published snapshot without waiting for a tick. Clip indices are
zero-based. While the player has no ready clip, `ce_actor_play_animation()`
returns `CE_NOT_READY` and `ce_actor_animation_load_status()` reports `none`,
`loading`, `ready` or `error`. `ce_actor_play_animation()` requires a non-null,
non-empty clip id and a finite, non-negative blend time.

### Vision and camera

`ce_vision_settings` has a closed value set: `render_mode` is one of
`path_tracing`, `restir`, `ssat`, `progressive_path_tracing`, `svgf`; `denoiser`
is one of `scene`, `svgf`, `reblur`, `relax`. Invalid strings return
`CE_INVALID_ARGUMENT`. `ce_camera_set_vision_with_overrides()` accepts empty
override strings to preserve the corresponding SDK settings; non-empty strings
are JSON and are validated by the SDK.

### Environment, screenshots and triggers

`ce_scene_set_environment_with_lighting()` with an empty authored-lighting string
preserves the scene's current authored lighting; it does not clear it.

`ce_screenshot_desc.path` must be non-null and non-empty.
`ce_screenshot_desc.timings_path` must be non-null (`""` disables timings). A
screenshot handle stays alive until its scene is destroyed or the engine is shut
down; there is no separate screenshot-release function.

`ce_scene_poll_triggers()` consumes the scene's edge events and returns a
`ce_trigger_events` snapshot. The snapshot is not scene-bound and remains valid
until `ce_trigger_events_release()` or `ce_shutdown()`. Releasing consumes it;
a second release returns `CE_NOT_FOUND`. Event records expose their numeric
`id` and `entered` flag; the name and target GUID use caller buffers.
`ce_trigger_event.id` is the SDK trigger id, not a `ce_trigger` handle and must
not be passed to `ce_scene_destroy_trigger()`.

### Audio

`ce_sound_desc.source` is zero for a scene sound, or an Actor handle in the same
scene for positional playback. The path must be non-null and non-empty. The
returned sound handle is scene-bound and is removed when stopped, when its scene
is destroyed, or at shutdown.

## C++ SDK Coverage

Legend: **Covered** means a C ABI path exists; **N/A** means the C++ surface is a
raw id/operator or a full-host capability explicitly outside this scene ABI.
Deferred items are listed at the end.

### Engine

| C++ public method | C ABI mapping | Notes |
| --- | --- | --- |
| `Engine::instance()` | N/A | Process singleton; there is no C handle for the Engine object. |
| `Engine::initialize(desc)` | `ce_initialize` + `ce_engine_desc_default` | Scene systems only; `CE_SYSTEMS_SCENE` mask rules apply. |
| `Engine::shutdown()` | `ce_shutdown` | Clears C ABI registries; no reinitialization afterward. |
| `Engine::tick(dt)` | `ce_tick` | Host thread, one tick at a time. |
| `Engine::pump_ui()` | Removed from SDK | UI pumping is a host-layer call (`Corona::Sdk::pump_host_ui`) and is not part of the public C++ SDK or C ABI. |
| `Engine::flush()` | `ce_flush` | Waits for the current boundary. |
| `Engine::request_exit()` | `ce_request_exit` | |
| `Engine::should_exit()` | `ce_should_exit` | |
| `Engine::create_scene(desc)` | `ce_scene_create` + `ce_scene_desc_default` | |
| `Engine::destroy_scene(scene)` | `ce_scene_destroy` | |
| `Engine::scenes()` | `ce_engine_scene_count` / `ce_engine_scene_at` | Enumerates the engine's live scene list, including scenes created through C++; scene handles are stable engine-owned tokens and become invalid after engine-side destruction. |
| Engine constructor | N/A | Singleton. |
| `ce_abi_version`, `ce_initialized`, `ce_status_string`, `ce_last_error` | C-only diagnostics | Not C++ SDK methods; described in the header. |

### Scene

| C++ public method | C ABI mapping |
| --- | --- |
| `Scene::operator bool()` | Handle validity through C ABI calls (invalid handles return `CE_NOT_FOUND`). |
| `Scene::name()` | `ce_scene_name` |
| `Scene::set_name(name)` | `ce_scene_set_name` |
| `Scene::revision()` | `ce_scene_revision` |
| `Scene::create_actor(desc)` | `ce_actor_create` + `ce_actor_desc_default` |
| `Scene::import_model(path, desc)` | `ce_model_import` |
| `Scene::model_state(model)` | `ce_model_state` |
| `Scene::release_model(model)` | `ce_model_release` |
| `Scene::destroy_actor(actor)` | `ce_actor_destroy` |
| `Scene::actor(ActorId)` | N/A: raw `ActorId` is replaced by scene-scoped `ce_actor`; use `ce_scene_actor_at` or `ce_scene_actor_by_guid`. |
| `Scene::actor_by_guid(guid)` | `ce_scene_actor_by_guid` |
| `Scene::create_trigger(target, radius, name)` | `ce_scene_create_trigger` |
| `Scene::destroy_trigger(id)` | `ce_scene_destroy_trigger` |
| `Scene::poll_triggers(observer)` | `ce_scene_poll_triggers` + `ce_trigger_events_*` queries |
| `Scene::actors()` | `ce_scene_actor_count` / `ce_scene_actor_at` |
| `Scene::actor_count()` | `ce_scene_actor_count` |
| `Scene::create_camera(desc)` | `ce_camera_create` + `ce_camera_desc_default` |
| `Scene::destroy_camera(camera)` | `ce_camera_destroy` |
| `Scene::camera(CameraId)` | N/A: raw `CameraId` is replaced by scene-scoped `ce_camera`; use `ce_scene_camera_at`. |
| `Scene::camera_count()` | `ce_scene_camera_count` |
| `Scene::cameras()` | `ce_scene_camera_count` / `ce_scene_camera_at` |
| `Scene::set_environment(environment)` | `ce_scene_set_environment` |
| `Scene::set_environment(environment, authored_lighting)` | `ce_scene_set_environment_with_lighting` |
| `Scene::environment()` | `ce_scene_get_environment` |
| `Scene::set_enabled(bool)` / `enabled()` | `ce_scene_set_enabled` / `ce_scene_enabled` |
| `Scene::set_simulation_enabled(bool)` / `simulation_enabled()` | `ce_scene_set_simulation_enabled` / `ce_scene_simulation_enabled` |
| `Scene::set_active_camera(camera)` | `ce_scene_set_active_camera` |
| `Scene::active_camera()` | `ce_scene_active_camera` |
| `Scene::bounds()` | `ce_scene_bounds` |
| `Scene::assets()` | `ce_scene_assets` |
| `Scene::play_sound(desc)` | `ce_scene_play_sound` |
| `Scene::stop_sound(id)` | `ce_scene_stop_sound` |
| `Scene::sound_count()` | `ce_scene_sound_count` |
| `Scene::request_screenshot(desc)` | `ce_scene_request_screenshot` |
| `Scene::screenshot_state(id)` | `ce_scene_screenshot_state` + `ce_scene_screenshot_path` |
| Scene constructor/destructor | N/A: SDK-owned object. |

### Actor

| C++ public method | C ABI mapping |
| --- | --- |
| `Actor::operator bool()` | Handle validity through C ABI calls. |
| `Actor::id()` | N/A: raw `ActorId` is replaced by scene-scoped `ce_actor`. |
| `Actor::name()` / `set_name(name)` | `ce_actor_name` / `ce_actor_set_name` |
| `Actor::guid()` | `ce_actor_guid` |
| `Actor::model_path()` | `ce_actor_model_path` |
| `Actor::transform()` / `set_transform(transform)` | `ce_actor_get_transform` / `ce_actor_set_transform` |
| `Actor::matrix()` / `set_matrix(matrix)` | `ce_actor_get_matrix` / `ce_actor_set_matrix` |
| `Actor::visible()` / `set_visible(bool)` | `ce_actor_visible` / `ce_actor_set_visible` |
| `Actor::material_count()` | `ce_actor_material_count` |
| `Actor::material(index)` | `ce_actor_material_get` + `ce_actor_material_name` |
| `Actor::material_overrides()` | `ce_actor_material_override_get` + `ce_actor_material_override_name` |
| `Actor::set_material_overrides(overrides)` | `ce_actor_set_material_overrides` |
| `Actor::bounds()` | `ce_actor_get_bounds` |
| `Actor::asset_state()` | `ce_actor_asset_state` |
| `Actor::mechanics()` / `set_mechanics(state)` | `ce_actor_get_mechanics` / `ce_actor_set_mechanics` |
| `Actor::has_body()` | `ce_actor_has_body` |
| `Actor::move(input)` / `move_state()` | `ce_actor_move` / `ce_actor_get_move_state` |
| `Actor::set_foot_plant(bone, ...)` / `clear_foot_plant(bone)` | `ce_actor_set_foot_plant` / `ce_actor_clear_foot_plant` |
| `Actor::animation_state()` | `ce_actor_animation_state`, current/target/load status/error and clip queries |
| `Actor::play_animation(clip, blend)` | `ce_actor_play_animation` |
| `Actor::pause_animation(bool)` | `ce_actor_pause_animation` |
| `Actor::stop_animation()` | `ce_actor_stop_animation` |
| `Actor::set_animation_speed(speed)` | `ce_actor_set_animation_speed` |
| `Actor::set_animation_loop(bool)` | `ce_actor_set_animation_loop` |
| Actor constructor | N/A: created through `ce_actor_create`. |

### Camera

| C++ public method | C ABI mapping |
| --- | --- |
| `Camera::operator bool()` | Handle validity through C ABI calls. |
| `Camera::id()` | N/A: raw `CameraId` is replaced by scene-scoped `ce_camera`. |
| `Camera::pose()` / `set_pose(pose)` | `ce_camera_get_pose` / `ce_camera_set_pose` |
| `Camera::view()` / `set_view(view)` | `ce_camera_get_view` / `ce_camera_set_view` |
| `Camera::projection()` / `set_projection(projection)` | `ce_camera_get_projection` / `ce_camera_set_projection` |
| `Camera::set_vision(settings)` | `ce_camera_set_vision` |
| `Camera::set_vision(settings, restir, reblur)` | `ce_camera_set_vision_with_overrides` |
| `Camera::vision()` | `ce_camera_vision_render_mode`, `ce_camera_vision_denoiser`, `ce_camera_vision_denoise` |
| Camera constructor | N/A: created through `ce_camera_create`. |

### Value and handle types

| C++ type | C ABI type | Notes |
| --- | --- | --- |
| `CoronaHeader` | `ce_header` | `size`, `version`; same layout. |
| `Status` | `ce_status` | Numeric values are compile-time asserted equal. |
| `ActorId`, `CameraId`, `ModelId`, `SoundId`, `ScreenshotId`, `TriggerId` | `ce_actor`, `ce_camera`, `ce_model`, `ce_sound`, `ce_screenshot`, `ce_trigger` | C handles are opaque, session-local tokens; they are not raw SDK ids. Trigger event ids remain raw SDK TriggerIds. |
| `Transform`, `Pose`, `View`, `Projection`, `Aabb`, `ktm::fvec3`, `ktm::fmat4x4` | `ce_transform`, `ce_pose`, `ce_view`, `ce_projection`, `ce_aabb`, `ce_vec3`, `ce_mat4` | `ce_mat4` is column-major. |
| `MechanicsDesc`, `MechanicsState`, `MoveInput`, `MoveState` | `ce_mechanics_desc`, `ce_mechanics_state`, `ce_move_input`, `ce_move_state` | |
| `EnvironmentDesc` | `ce_environment_desc` | |
| `MaterialTexture`, `MaterialSlot`, `PrincipledDesc`, `MaterialOverride`, `MaterialState`, `Color4` | `ce_material_texture`, `ce_material_slot`, `ce_principled_desc`, `ce_material_override`, `ce_material_state`, `ce_color4` | Fixed layouts; optional fields use explicit flags. |
| `AnimationState`, `AnimationClipInfo` | `ce_animation_state`, `ce_animation_clip_info` plus string queries | Strings use caller buffers. |
| `SoundDesc`, `ScreenshotDesc`, `ScreenshotState` | `ce_sound_desc`, `ce_screenshot_desc`, `ce_screenshot_state` | Screenshot path is a separate query. |
| `TriggerEvent` | `ce_trigger_event` plus name/target queries | Event snapshots use a releaseable handle. |
| `ActorDesc`, `SceneDesc`, `GeometryDesc`, `CameraDesc`, `EngineDesc` | matching `ce_*_desc` types | Versioned with `ce_header`. |

### C-only entry points

These functions have no one-to-one C++ method; they are the C boundary's own
lifecycle, descriptor, enumeration and snapshot helpers:

| Functions | Purpose |
| --- | --- |
| `ce_abi_version`, `ce_status_string`, `ce_last_error`, `ce_initialized` | ABI/status/diagnostic/runtime-state helpers. |
| `ce_engine_desc_default`, `ce_scene_desc_default`, `ce_geometry_desc_default`, `ce_actor_desc_default`, `ce_camera_desc_default` | Versioned descriptor initialization. |
| `ce_mechanics_desc_default`, `ce_mechanics_state_default`, `ce_move_input_default`, `ce_environment_desc_default`, `ce_vision_settings_default`, `ce_mat4_identity` | Value/default helpers. |
| `ce_sound_desc_default`, `ce_screenshot_desc_default`, `ce_material_texture_default`, `ce_material_slot_default`, `ce_principled_desc_default`, `ce_material_override_default` | Value/default helpers for the Phase 2B/2C types. |
| `ce_engine_scene_count`, `ce_engine_scene_at` | Query the engine's authoritative scene list and map each live scene to a `ce_scene` handle. |
| `ce_trigger_events_count`, `ce_trigger_events_get`, `ce_trigger_events_name`, `ce_trigger_events_target`, `ce_trigger_events_release` | Inspect/release a `ce_scene_poll_triggers()` snapshot. |
| `ce_model_import`, `ce_model_state`, `ce_model_release` | Map `Scene::import_model` / `model_state` / `release_model`; handles are scene-scoped. |
| `ce_texture_import` | Import a texture resource by path; returns the resource id used by `ce_material_texture.resource_id`. |

## Explicitly Not Applicable / Deferred

- UI, Script and Network systems, CEF, custom UI callbacks and the full-host
  surface are outside the scene C ABI. UI pumping and the CEF dynamic bridge
  (`Corona::Host::Bridge`) are host-layer capabilities and no longer part of the
  C++ SDK.
- Editor host RPC (`editor.signal` / `editor.results`), the editor signal
  mailbox, and project/blueprint services are host state. The C ABI does not
  expose them; the embedded Python host reaches the mailbox through a host
  callback boundary while it is being extracted from the engine.
- Callbacks, function-pointer dispatch tables and callback-based async results
  are not part of version 1. Async state is queried through the dedicated
  functions.
- Multi-engine processes, serialization/persistence of handles, and handle use
  across processes are not supported.
- The raw-id C++ lookups (`Scene::actor(ActorId)`, `Scene::camera(CameraId)`,
  `Actor::id()`, `Camera::id()`) are intentionally not exposed; use C handles and
  the count/at/by-guid queries.
- A C++ shared-library ABI and a C++ convenience wrapper are not promised; the
  C++ SDK remains the tree-internal source-level scene interface. Editor/host
  integrations (UI pump, CEF bridge) live outside it.
- The static SDK archive does not promise the C ABI. The C ABI object library is
  linked into the shared `corona_sdk.dll` and the tree-internal bridge/tests.
- The C++ source SDK header is `src/sdk/CoronaEngine.h` and is tree-internal; the
  public `include/` directory and installed packages contain only
  `CoronaEngineC.h`. The C++ header is not installed.
