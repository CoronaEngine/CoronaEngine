#include <concurrency/dispatch.h>
#include <CoronaEngine.h>

#include <ecs/structural_commands.h>
#include <kernel/core/kernel_context.h>
#include <kernel/state.h>
#include <kernel/system/i_system_manager.h>
#include <resource/model_import_options.h>
#include <resource/resource_manager.h>
#include <resource/types/animation_pose.h>
#include <resource/types/animation_player.h>
#include <resource/types/scene.h>
#include <core/shared_data_hub.h>
#include <systems/geometry/geometry_commands.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_commands.h>
#include <systems/mechanics/mechanics_system.h>
#include <systems/optics/environment_commands.h>
#include <systems/optics/material_source.h>
#include <systems/optics/optics_commands.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>

#include "operation_scope.h"
#include "scene_state.h"

namespace Corona::Sdk {

// Caller holds the scene lock. A failed event allocation must never turn an
// accepted edit into a failed write. A gap forces lagging readers to resync.
void detail::changed(detail::SceneState& state, const char* kind, const std::string& guid,
             const char* property, bool attributed) noexcept {
    ++state.change_sequence;
    ++state.revision;
    try {
        state.changes.push_back({state.change_sequence, state.revision, kind, guid, property,
                                 attributed ? operation_id : std::string{}});
        if (state.changes.size() > 1024) state.changes.pop_front();
    } catch (...) {
        state.changes.clear();
    }
}


namespace {

/// Short, never held across a call that waits for the DAG boundary.
using detail::SceneGuard;

using detail::operation_id;

std::uint64_t next_actor_id(std::size_t index, std::uint32_t generation) {
    // index is 1-based so that a zero handle stays invalid.
    return make_handle(static_cast<std::uint32_t>(index), generation);
}

ActorId decode(std::uint64_t bits) { return ActorId{bits}; }

AssetState asset_state_of(const detail::ActorRecord& record) {
    if (record.geometry_handle == 0) return AssetState::Failed;
    // Reads never leave the published snapshot: the registry belongs to the DAG thread, and a
    // direct `try_get` here raced every structural change the boundary applied afterwards. A
    // geometry that is not in a snapshot yet was just created, so "not ready" is the honest
    // answer rather than "failed".
    const auto row =
        Corona::SharedDataHub::instance().geometry_scene_row(record.geometry_handle);
    if (!row) return AssetState::Queued;
    switch (row->gpu_build_state) {
        case GeometryDevice::GpuBuildState::Failed:
            return AssetState::Failed;
        case GeometryDevice::GpuBuildState::Ready:
            return AssetState::Ready;
        default:
            break;
    }
    return AssetState::Loading;
}

detail::CameraRecord* live_camera_record(detail::SceneState& state, CameraId id) {
    if (id.bits == 0) return nullptr;
    const auto index = static_cast<std::uint32_t>(id.bits & 0xffffffffu);
    const auto generation = static_cast<std::uint32_t>(id.bits >> 32);
    if (index == 0 || index > state.cameras.size()) return nullptr;
    auto& record = state.cameras[index - 1];
    if (!record || !record->alive || record->generation != generation) return nullptr;
    return record.get();
}

CameraId camera_id_for(std::size_t index, std::uint32_t generation) {
    return CameraId{make_handle(static_cast<std::uint32_t>(index), generation)};
}

detail::ActorRecord* live_record(detail::SceneState& state, ActorId id) {
    if (!is_valid(id)) return nullptr;
    const std::uint32_t index = handle_index(id);
    if (index == 0 || index > state.actors.size()) return nullptr;
    auto& record = state.actors[index - 1];
    if (!record || !record->alive) return nullptr;
    if (record->generation != handle_generation(id)) return nullptr;
    return record.get();
}

// Some animation calls release the scene lock before interacting with the player.
void notify_if_live(detail::SceneState& state, ActorId id, const char* property) {
    std::lock_guard lock(state.mutex);
    if (const auto* record = live_record(state, id))
        changed(state, "ActorPropertyChanged", record->guid, property);
}

/// FootPlant edits are list replacements: read the published IK chains, add/remove one entry and
/// push the whole list through the geometry command channel. Reading the snapshot (not the live
/// component) keeps the write on the Geometry owner and avoids a cross-thread vector race.
Status edit_foot_plant(detail::SceneState& state, ActorId id, std::string_view bone,
                       int chain_length, float damping, float weight_decay, bool remove) {
    if (bone.empty()) return Status::InvalidArgument;
    if (!remove &&
        (chain_length < 2 || chain_length > 64 || !std::isfinite(damping) || damping < 0.0f ||
         damping > 1.0f || !std::isfinite(weight_decay) || weight_decay < 0.0f ||
         weight_decay > 100.0f)) {
        return Status::InvalidArgument;
    }

    std::uintptr_t geometry_handle = 0;
    {
        std::lock_guard lock(state.mutex);
        const auto* record = live_record(state, id);
        if (record == nullptr) return Status::StaleHandle;
        // FootPlant is driven by the mechanics ground cache, which only walks actors with a body.
        if (record->mechanics_handle == 0) return Status::NotFound;
        geometry_handle = record->geometry_handle;
    }
    if (geometry_handle == 0) return Status::NotReady;

    const auto row = Corona::SharedDataHub::instance().geometry_scene_row(geometry_handle);
    if (!row || row->model_id == 0) return Status::NotReady;

    auto scene_read =
        Corona::Resource::ResourceManager::get_instance().acquire_read<Corona::Resource::Scene>(
            row->model_id);
    if (!scene_read.valid() || !scene_read->data.skeleton.has_value()) return Status::NotReady;
    const auto& skeleton = *scene_read->data.skeleton;

    int node_index = -1;
    for (std::size_t i = 0; i < skeleton.nodes.size(); ++i) {
        if (skeleton.nodes[i].name != bone) continue;
        if (node_index >= 0) return Status::InvalidArgument;  // ambiguous name
        node_index = static_cast<int>(i);
    }
    if (node_index < 0 || !Corona::Resource::is_valid_foot_ik_end_node(skeleton, node_index)) {
        return Status::InvalidArgument;
    }

    std::vector<Corona::Resource::IkChain> chains;
    if (row->ik_chains) chains = *row->ik_chains;

    chains.erase(std::remove_if(chains.begin(), chains.end(),
                                [&](const Corona::Resource::IkChain& chain) {
                                    if (chain.mode != Corona::Resource::IkChain::Mode::FootPlant) {
                                        return false;
                                    }
                                    return chain.end_bone_name == bone ||
                                           (chain.end_bone_name.empty() &&
                                            chain.end_node == node_index);
                                }),
                 chains.end());

    if (!remove) {
        Corona::Resource::IkChain chain;
        chain.id = "native-foot:" + std::string{bone};
        chain.end_bone_name = std::string{bone};
        chain.end_node = node_index;
        chain.chain_length = chain_length;
        chain.mode = Corona::Resource::IkChain::Mode::FootPlant;
        chain.contact_driven = false;
        chain.enabled = true;
        chain.weight = 1.0f;
        chain.damping = damping;
        chain.max_iterations = 10;
        chain.tolerance = 1e-3f;
        chain.contact_normal_offset = 0.0f;
        chain.contact_weight_rise = 8.0f;
        chain.contact_weight_decay = weight_decay;
        chains.push_back(std::move(chain));
    }

    Corona::GeometryCommand command{};
    command.geometry_handle = geometry_handle;
    command.fields = Corona::GeometryField::IkChains;
    command.ik_chains = std::move(chains);
    std::lock_guard lock(state.mutex);
    const auto* record = live_record(state, id);
    if (!record) return Status::StaleHandle;
    (void)Dispatch::post(Corona::GeometryCommandChannel::instance().commands(), std::move(command));
    changed(state, "ActorPropertyChanged", record->guid, "footPlant");
    return Status::Ok;
}

Status move_status_from(std::string_view status) {
    if (status == "success") return Status::Ok;
    if (status == "invalid") return Status::InvalidArgument;
    if (status == "stale_scene") return Status::StaleHandle;
    if (status == "unsupported_compound") return Status::Unsupported;
    if (status.empty() || status == "unavailable" || status == "pending" ||
        status == "expired" || status == "stopped" || status == "superseded") {
        return Status::NotReady;
    }
    return Status::Internal;
}


std::string mint_guid() {
    static std::atomic<std::uint64_t> counter{1};
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "sdk-%016llx",
                  static_cast<unsigned long long>(counter.fetch_add(1)));
    return buffer;
}

/// The SDK's `BodyType` and the engine's `Corona::BodyType` are different enums with different
/// orders, so the mapping is explicit rather than a cast.
Corona::BodyType to_engine_body_type(BodyType body) {
    switch (body) {
        case BodyType::Static:
            return Corona::BodyType::Static;
        case BodyType::Phantom:
            return Corona::BodyType::Phantom;
        case BodyType::Kinematic:
            return Corona::BodyType::Kinematic;
        case BodyType::Dynamic:
            break;
    }
    return Corona::BodyType::Dynamic;
}

BodyType to_sdk_body_type(Corona::BodyType body) {
    switch (body) {
        case Corona::BodyType::Static:
            return BodyType::Static;
        case Corona::BodyType::Phantom:
            return BodyType::Phantom;
        case Corona::BodyType::Kinematic:
            return BodyType::Kinematic;
        case Corona::BodyType::Dynamic:
            break;
    }
    return BodyType::Dynamic;
}

/// `bool lock[3]` -> bit0..2, the engine's axis-lock mask.
std::uint8_t pack_axis_lock(const std::array<bool, 3>& lock) {
    return static_cast<std::uint8_t>((lock[0] ? 0x1u : 0u) | (lock[1] ? 0x2u : 0u) |
                                     (lock[2] ? 0x4u : 0u));
}

Corona::Resource::ModelImportOptions import_options(const ActorDesc& desc) {
    Corona::Resource::ModelImportOptions options{};
    if (desc.geometry) {
        const std::uint32_t flags = desc.geometry->import_flags;
        options.scene_geometry = (flags & 1u) != 0;
        options.flip_uvs = (flags & 2u) != 0;
        options.flip_normals = (flags & 4u) != 0;
        options.face_normals = (flags & 8u) != 0;
    }
    return options;
}

void push_transform(detail::ActorRecord& record, const Transform& transform) {
    if (record.transform_handle == 0) return;
    Corona::TransformUpdateCommand command{};
    command.transform_handle = record.transform_handle;
    // Publish the whole TRS as a single edit.
    command.fields = Corona::TransformField::All;
    command.position = transform.position;
    command.euler_rotation =
        ktm::fvec3{transform.rotation.pitch, transform.rotation.yaw, transform.rotation.roll};
    command.scale = transform.scale;
    Corona::SharedDataHub::instance().enqueue_transform_update(command);
}

void push_visibility(detail::ActorRecord& record, bool visible) {
    if (record.optics_handle == 0) return;
    Corona::OpticsUpdateCommand command{};
    command.optics_handle = record.optics_handle;
    command.fields = Corona::OpticsField::Visible;
    command.visible = visible;
    Corona::OpticsCommandChannel::instance().write(command);
    record.visible = visible;
}

Corona::Materials::Overrides to_engine_overrides(const std::vector<MaterialOverride>& overrides) {
    Corona::Materials::Overrides result;
    result.reserve(overrides.size());
    for (const auto& source : overrides) {
        Corona::Materials::Override target;
        target.material = source.name.empty() ? std::string{"*"} : source.name;
        target.index = source.index;
        if (source.base_color) {
            target.base_color = std::array<float, 4>{source.base_color->r, source.base_color->g,
                                                     source.base_color->b, source.base_color->a};
        }
        auto set_vec3 = [](std::optional<std::array<float, 3>>& out,
                           const std::optional<ktm::fvec3>& in) {
            if (in) out = std::array<float, 3>{in->x, in->y, in->z};
        };
        set_vec3(target.emissive, source.emissive);
        set_vec3(target.specular_color, source.specular_color);
        target.metallic = source.metallic;
        target.roughness = source.roughness;
        target.transmission = source.transmission;
        target.anisotropic = source.anisotropic;
        target.ior = source.ior;
        target.specular_factor = source.specular_factor;
        target.normal_scale = source.normal_scale;
        target.occlusion_strength = source.occlusion_strength;
        target.clearcoat = source.clearcoat;
        target.clearcoat_roughness = source.clearcoat_roughness;
        target.unlit = source.unlit;
        target.double_sided = source.double_sided;
        result.push_back(std::move(target));
    }
    return result;
}

void push_materials(detail::ActorRecord& record, const std::vector<MaterialOverride>& overrides) {
    if (record.optics_handle == 0) return;
    Corona::OpticsUpdateCommand command{};
    command.optics_handle = record.optics_handle;
    command.geometry_handle = static_cast<Corona::EntityId>(record.geometry_handle);
    command.fields = Corona::OpticsField::MaterialOverrides;
    command.material_overrides =
        std::make_shared<const Corona::Materials::Overrides>(to_engine_overrides(overrides));
    Corona::OpticsCommandChannel::instance().write(command);
}

using SdkJson = nlohmann::json;

SdkJson texture_node(const Corona::Sdk::MaterialTexture& texture) {
    SdkJson node{{"kind", "image"},
                 {"encoding", texture.encoding.empty() ? "srgb" : texture.encoding},
                 {"uv", texture.uv}, {"wrap", texture.wrap}, {"filter", texture.filter}};
    if (texture.resource_id) {
        node["resource_id"] = *texture.resource_id;
    } else {
        node["path"] = texture.path;
    }
    return node;
}

SdkJson slot_expression(const Corona::Sdk::MaterialSlot& slot, bool rgb) {
    SdkJson value;
    if (slot.texture) {
        value = texture_node(*slot.texture);
        if (slot.texture_sqrt) {
            value = SdkJson{{"kind", "sqrt"}, {"a", value}};
        }
    }
    if (slot.constant) {
        SdkJson constant = rgb
            ? SdkJson::array({slot.constant->x, slot.constant->y, slot.constant->z})
            : SdkJson::array({slot.constant->x});
        value = value.is_null()
                    ? constant
                    : SdkJson{{"kind", "multiply"}, {"a", value}, {"b", constant}};
    }
    return value;
}

float slot_scalar(const Corona::Sdk::MaterialSlot& slot, float fallback) {
    return slot.constant ? slot.constant->x : fallback;
}

Corona::Materials::Principled to_engine_principled(
        const Corona::Sdk::PrincipledDesc& appearance) {
    Corona::Materials::Principled result;
    auto& surface = result.surface;

    if (appearance.base_color.constant) {
        surface.base_color = {appearance.base_color.constant->x, appearance.base_color.constant->y,
                              appearance.base_color.constant->z, 1.0f};
    }
    surface.roughness = slot_scalar(appearance.roughness, surface.roughness);
    surface.metallic = slot_scalar(appearance.metallic, surface.metallic);
    surface.transmission = slot_scalar(appearance.transmission, surface.transmission);
    surface.clearcoat = slot_scalar(appearance.coat, surface.clearcoat);
    surface.clearcoat_roughness = slot_scalar(appearance.coat_roughness, surface.clearcoat_roughness);
    if (appearance.emission && appearance.emission->constant) {
        surface.emissive = {appearance.emission->constant->x, appearance.emission->constant->y,
                            appearance.emission->constant->z};
    }
    surface.double_sided = appearance.two_sided;

    SdkJson expressions = SdkJson::object();
    const auto put = [&expressions](const char* key, const Corona::Sdk::MaterialSlot& slot,
                                    bool rgb) {
        SdkJson value = slot_expression(slot, rgb);
        if (!value.is_null()) expressions[key] = std::move(value);
    };
    put("base_color", appearance.base_color, true);
    put("roughness", appearance.roughness, false);
    put("metallic", appearance.metallic, false);
    put("transmission", appearance.transmission, false);
    put("coat", appearance.coat, false);
    put("coat_roughness", appearance.coat_roughness, false);
    if (appearance.emission) put("emission", *appearance.emission, true);
    if (appearance.normal) expressions["normal"] = texture_node(*appearance.normal);
    expressions["two_sided"] = appearance.two_sided;

    // Keep the authored source intact. Overrides are resolved per mesh at use
    // time so indexed edits and clearing/replacing edits also work.
    result.expressions = std::make_shared<const nlohmann::json>(std::move(expressions));
    return result;
}

void push_principled(detail::ActorRecord& record,
                     const Corona::Sdk::PrincipledDesc& appearance) {
    if (record.optics_handle == 0) return;
    Corona::OpticsUpdateCommand command{};
    command.optics_handle = record.optics_handle;
    command.geometry_handle = static_cast<Corona::EntityId>(record.geometry_handle);
    command.fields = Corona::OpticsField::Principled;
    command.principled = std::make_shared<const Corona::Materials::Principled>(
        to_engine_principled(appearance));
    Corona::OpticsCommandChannel::instance().write(command);
}

// One counted cache pin per scene and model, shared by all local handles and actors.
// Both helpers run with the scene lock held, including failed-create rollback.
detail::ModelRecord& retain_model(detail::SceneState& scene, std::uint64_t uid) {
    auto& model = scene.models[uid];
    if (model.references++ == 0) {
        model.uid = uid;
        Corona::Resource::ResourceManager::get_instance().retain_pin(uid);
    }
    return model;
}

bool release_model_reference(detail::SceneState& scene, std::uint64_t uid) {
    const auto model = scene.models.find(uid);
    if (model == scene.models.end()) return false;
    if (--model->second.references == 0) {
        Corona::Resource::ResourceManager::get_instance().release_pin(uid);
        scene.models.erase(model);
    }
    return true;
}

// Device lifetime belongs to the bundle. Scene commands retire the separate relations.
void release_actor_bundle(detail::ActorRecord& record) {
    auto& hub = Corona::SharedDataHub::instance();
    hub.clear_actor_metadata(record.actor_handle);
    hub.clear_transform_updates(record.transform_handle);
    // Release users before their geometry and transform, without waiting for the DAG.
    for (const auto handle : {record.actor_handle, record.profile_handle, record.optics_handle,
                              record.acoustics_handle, record.mechanics_handle, record.geometry_handle,
                              record.transform_handle, record.model_resource_handle}) {
        if (handle != 0) (void)Corona::Ecs::request_destroy_entity(handle, "destroy_actor_bundle");
    }
    record.alive = false;
    ++record.generation;
}

}  // namespace

void detail::release_scene_actors(SceneState& scene) {
    for (auto& actor : scene.actors) {
        if (actor && actor->alive) release_actor_bundle(*actor);
    }
    scene.loading_assets.clear();
    changed(scene, "SceneReset", {});
    scene.by_guid.clear();
    scene.actors.clear();
    for (const auto& [uid, model] : scene.models) {
        Corona::Resource::ResourceManager::get_instance().release_pin(uid);
    }
    scene.models.clear();
}

std::string exchange_operation_id(std::string id) {
    return std::exchange(operation_id, std::move(id));
}

SceneChanges Scene::changes_since(std::uint64_t sequence) const {
    if (!impl_) return {0, true, {}};
    SceneGuard lock(impl_);
    auto& state = *impl_;
    for (auto it = state.loading_assets.begin(); it != state.loading_assets.end();) {
        const auto* actor = live_record(state, decode(it->first));
        if (!actor) {
            it = state.loading_assets.erase(it);
            continue;
        }
        const auto asset = asset_state_of(*actor);
        if (asset != it->second) {
            changed(state, "AssetStateChanged", actor->guid, "asset_state", false);
            it->second = asset;
        }
        if (asset == AssetState::Ready || asset == AssetState::Failed)
            it = state.loading_assets.erase(it);
        else
            ++it;
    }
    SceneChanges result{state.change_sequence, false, {}};
    const auto count = state.change_sequence - sequence;
    if (sequence > state.change_sequence || count > state.changes.size()) {
        result.reset_required = true;
        // Consumers still need the terminal event to release their subscription
        // if the scene was destroyed while its incremental history overflowed.
        if (!state.alive && !state.changes.empty() && state.changes.back().kind == "SceneReset") {
            result.events.push_back(state.changes.back());
        }
    } else if (count) {
        result.events.assign(state.changes.end() - static_cast<std::ptrdiff_t>(count), state.changes.end());
    }
    return result;
}

Scene::Scene(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

Scene::operator bool() const {
    if (!impl_) return false;
    SceneGuard lock(impl_);
    return impl_->alive && impl_->scene_handle != 0;
}

std::string Scene::name() const {
    if (!impl_) return {};
    SceneGuard lock(impl_);
    return impl_->name;
}

std::uint64_t Scene::revision() const {
    if (!impl_) return 0;
    SceneGuard lock(impl_);
    return impl_->revision;
}

std::uint64_t Scene::internal_id() const {
    if (!impl_) return 0;
    SceneGuard lock(impl_);
    if (!impl_->alive || impl_->scene_handle == 0) return 0;
    return static_cast<std::uint64_t>(impl_->scene_handle);
}

Status Scene::set_name(std::string_view name) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    impl_->name = std::string{name};
    ++impl_->revision;
    return Status::Ok;
}

Result<ModelId> Scene::import_model(std::string_view path, const GeometryDesc& desc) {
    if (!impl_) return Status::ShuttingDown;
    if (path.empty()) return Status::InvalidArgument;

    // The resource id is derived from the normalised path plus the import options, so the
    // handle is known before the background parse finishes.
    std::filesystem::path normalized;
    try {
        normalized = std::filesystem::weakly_canonical(
            std::filesystem::absolute(std::filesystem::path{std::string{path}}));
    } catch (const std::filesystem::filesystem_error&) {
        return Status::InvalidArgument;
    }

    Corona::Resource::ModelImportOptions options{};
    options.scene_geometry = (desc.import_flags & 1u) != 0;
    options.flip_uvs = (desc.import_flags & 2u) != 0;
    options.flip_normals = (desc.import_flags & 4u) != 0;
    options.face_normals = (desc.import_flags & 8u) != 0;

    const auto uid = Corona::Resource::ResourceManager::import_uid(normalized, options);
    if (uid == 0) return Status::InvalidArgument;

    auto& manager = Corona::Resource::ResourceManager::get_instance();
    {
        SceneGuard lock(impl_);
        if (!impl_->alive) return Status::ShuttingDown;
        retain_model(*impl_, uid).path = normalized.string();
    }

    // Queueing the parse is the one resource-manager call that does real work; it runs outside
    // the scene lock.
    manager.import_async(normalized, options);

    return ModelId{uid};
}

AssetState Scene::model_state(ModelId model) const {
    if (model.bits == 0) return AssetState::Failed;
    auto& manager = Corona::Resource::ResourceManager::get_instance();
    const auto info = manager.entry_info(model.bits);
    if (!info) return AssetState::Queued;
    switch (info->state) {
        case Corona::Resource::LoadState::Failed: return AssetState::Failed;
        case Corona::Resource::LoadState::Ready: return AssetState::Ready;
        case Corona::Resource::LoadState::Loading: return AssetState::Loading;
        default: return AssetState::Queued;
    }
}

Status Scene::release_model(ModelId model) {
    if (!impl_) return Status::ShuttingDown;
    if (model.bits == 0) return Status::InvalidArgument;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    return release_model_reference(*impl_, model.bits) ? Status::Ok : Status::NotFound;
}

namespace {

Corona::Ecs::CreateActorBundlePayload make_actor_bundle(const ActorDesc& desc) {
    const std::uint64_t reuse_uid = desc.geometry ? desc.geometry->model_id : 0;
    const std::string model_path =
        (desc.geometry && reuse_uid == 0) ? desc.geometry->model : std::string{};
    const auto options = import_options(desc);

    Corona::Ecs::CreateActorBundlePayload bundle{};
    bundle.model_id = reuse_uid;
    bundle.transform.position = desc.transform.position;
    bundle.transform.euler_rotation = ktm::fvec3{desc.transform.rotation.pitch,
                                                 desc.transform.rotation.yaw,
                                                 desc.transform.rotation.roll};
    bundle.transform.scale = desc.transform.scale;
    bundle.visibility.visible = desc.visible;
    bundle.geometry.import_options = options;
    // An empty path needs no import; anything else enters the async import of GeometrySystem.
    bundle.geometry.gpu_build_state =
        reuse_uid != 0
            ? GeometryDevice::GpuBuildState::PendingBuild
            : (model_path.empty() ? GeometryDevice::GpuBuildState::Ready
                                  : GeometryDevice::GpuBuildState::PendingImport);
    bundle.model_source.path_utf8 = model_path;
    // GeometrySystem's load/unload path reads the model path and import options off the actor.
    bundle.model_path.value = model_path;
    bundle.actor.model_import_options = options;
    // Imported renderer scenes keep their authored units: the streaming budget must not evict
    // them while the async import still reports a zero AABB.
    bundle.streaming.pinned = options.scene_geometry;
    if (desc.mechanics) {
        // A body is opt-in through `ActorDesc::mechanics`; Geometry backfills its AABB when the
        // model import finishes.
        bundle.create_mechanics = true;
        bundle.mechanics.mass = desc.mechanics->mass;
        bundle.mechanics.restitution = desc.mechanics->restitution;
        bundle.mechanics.damping = desc.mechanics->damping;
        bundle.mechanics.body_type = to_engine_body_type(desc.mechanics->body);
        bundle.mechanics.linear_lock_mask = pack_axis_lock(desc.mechanics->lock_linear);
        bundle.mechanics.angular_lock_mask = pack_axis_lock(desc.mechanics->lock_angular);
    }
    return bundle;
}

}  // namespace

Result<Actor> Scene::create_actor(const ActorDesc& desc) {
    auto created = create_actors(std::span<const ActorDesc>{&desc, 1});
    if (!created) return created.status();
    return std::move(created.value().front());
}

Result<std::vector<Actor>> Scene::create_actors(std::span<const ActorDesc> descriptions) {
    if (!impl_) return Status::ShuttingDown;
    Corona::EntityId scene_handle = 0;
    {
        SceneGuard lock(impl_);
        if (!impl_->alive || impl_->scene_handle == 0) return Status::ShuttingDown;
        scene_handle = impl_->scene_handle;
    }

    std::vector<Actor> actors;
    if (descriptions.empty()) return actors;
    actors.reserve(descriptions.size());
    std::vector<Corona::Ecs::CreateActorBundlePayload> bundles;
    bundles.reserve(descriptions.size());
    for (const auto& desc : descriptions) {
        if (desc.geometry && desc.geometry->model_id &&
            model_state(ModelId{desc.geometry->model_id}) != AssetState::Ready) return Status::NotReady;
        bundles.push_back(make_actor_bundle(desc));
    }

    // Reserve reused models before releasing the lock for the structural wait.
    {
        SceneGuard lock(impl_);
        if (!impl_->alive) return Status::ShuttingDown;
        for (const auto& bundle : bundles) {
            if (bundle.model_id) retain_model(*impl_, bundle.model_id);
        }
    }

    std::vector<Corona::Ecs::ActorBundleHandles> created;
    const auto release_reservations = [&] {
        if (!impl_->alive) return; // Teardown already released the scene's pins.
        for (const auto& desc : descriptions) {
            if (desc.geometry && desc.geometry->model_id) release_model_reference(*impl_, desc.geometry->model_id);
        }
    };
    // Publish membership in the same tick as creation. A full FIFO must reject the
    // entire batch, leaving no queued references to actors that will be rolled back.
    const auto add_to_scene = [scene_handle](const auto& handles) {
        std::vector<Corona::SceneCommand> commands;
        commands.reserve(handles.size());
        for (const auto& entry : handles) {
            commands.push_back({scene_handle, Corona::SceneCommandKind::AddActor, entry.actor});
        }
        return Corona::SceneCommandChannel::instance().commands().push_batch(commands);
    };
    bool rejected = false;
    try {
        created = Corona::Ecs::request_create_actor_batch(std::move(bundles), add_to_scene, &rejected);
    } catch (...) {
        SceneGuard lock(impl_);
        release_reservations();
        throw;
    }

    SceneGuard lock(impl_);
    if (created.empty()) {
        release_reservations();
        return rejected ? Status::NotReady : Status::Internal;
    }
    const bool retired = !impl_->alive || impl_->scene_handle != scene_handle;
    for (std::size_t i = 0; i < created.size(); ++i) {
        const auto& handles = created[i];
        const auto& desc = descriptions[i];
        const auto reuse_uid = desc.geometry ? desc.geometry->model_id : 0;
        auto record = std::make_unique<detail::ActorRecord>();
        record->model_resource_handle = handles.model_resource;
        record->transform_handle = handles.transform;
        if (desc.mechanics) {
            const auto& body = *desc.mechanics;
            auto& initial = record->initial_mechanics.emplace();
            initial.body = body.body;
            initial.mass = body.mass;
            initial.restitution = body.restitution;
            initial.damping = body.damping;
            initial.lock_linear = body.lock_linear;
            initial.lock_angular = body.lock_angular;
        }
        record->geometry_handle = handles.geometry;
        record->mechanics_handle = handles.mechanics;
        record->optics_handle = handles.optics;
        record->acoustics_handle = handles.acoustics;
        record->profile_handle = handles.profile;
        record->actor_handle = handles.actor;
        record->move_state = std::make_shared<detail::MoveStateCell>();

        if (retired) {
            release_actor_bundle(*record);
            continue;
        }
        record->model_uid = reuse_uid;
        if (desc.geometry) record->model_path = desc.geometry->model;
        if (reuse_uid != 0) {
            const auto model = impl_->models.find(reuse_uid);
            if (model != impl_->models.end()) record->model_path = model->second.path;
        }
        record->materials = desc.materials;
        if (!record->materials.empty()) push_materials(*record, record->materials);
        if (desc.appearance) push_principled(*record, *desc.appearance);

        record->name = desc.name;
        record->guid = desc.guid.empty() ? mint_guid() : desc.guid;
        record->visible = desc.visible;
        Corona::SharedDataHub::instance().set_actor_guid(record->actor_handle, record->guid);
        record->alive = true;

        const std::uint64_t index = impl_->actors.size() + 1;
        const std::uint32_t generation = record->generation;
        const auto actor_bits = next_actor_id(index, generation);
        impl_->by_guid[record->guid] = actor_bits;
        impl_->actors.push_back(std::move(record));
        impl_->loading_assets.emplace(actor_bits, AssetState::Queued);
        changed(*impl_, "ActorCreated", impl_->actors.back()->guid);
        actors.push_back(Actor(impl_, decode(actor_bits)));
    }
    if (retired) return Status::ShuttingDown;
    return actors;
}

Status Scene::destroy_actor(Actor actor) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    if (actor.scene_ != impl_) return Status::NotFound;
    auto* record = live_record(*impl_, actor.id_);
    if (record == nullptr) return Status::StaleHandle;

    if (!Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::DestroyActor,
                                    record->actor_handle)) {
        return Status::NotReady;
    }
    impl_->by_guid.erase(record->guid);

    if (record->model_uid != 0) release_model_reference(*impl_, record->model_uid);
    release_actor_bundle(*record);
    impl_->loading_assets.erase(actor.id_.bits);
    changed(*impl_, "ActorDestroyed", record->guid);
    return Status::Ok;
}

Actor Scene::actor(ActorId id) const {
    if (!impl_) return Actor{};
    SceneGuard lock(impl_);
    if (!impl_->alive || live_record(*impl_, id) == nullptr) return Actor{};
    return Actor(impl_, id);
}

Actor Scene::actor_by_guid(std::string_view guid) const {
    if (!impl_) return Actor{};
    SceneGuard lock(impl_);
    if (!impl_->alive) return Actor{};
    const auto found = impl_->by_guid.find(std::string{guid});
    if (found == impl_->by_guid.end()) return Actor{};
    return actor(decode(found->second));
}

void detail::pin_scene(Kernel::State::ReadScope& scope, const std::shared_ptr<SceneState>& scene) {
    struct Version {
        std::shared_ptr<SceneState> scene;
        std::uint64_t revision;

        bool valid() const {
            std::lock_guard lock(scene->mutex);
            return scene->alive && scene->revision == revision;
        }
    };
    scope.pin(scene.get(), [&] {
        // Fixed lock order. All inputs overlap at the geometry publication
        // read. Release the locks before indexing rows or returning to script.
        auto environment = EnvironmentCommandChannel::instance().pin(scope);
        auto mechanics = MechanicsCommandChannel::instance().pin(scope);
        auto optics = OpticsCommandChannel::instance().pin(scope);
        SharedDataHub::instance().pin_scene_state(scope);
        return Version{scene, scene->revision};
    });
}

std::vector<Actor> Scene::actors() const {
    std::vector<Actor> result;
    if (!impl_) return result;
    SceneGuard lock(impl_);
    if (!impl_->alive) return result;
    result.reserve(impl_->actors.size());
    for (std::size_t index = 0; index < impl_->actors.size(); ++index) {
        const auto& record = impl_->actors[index];
        if (!record || !record->alive) continue;
        result.push_back(Actor(impl_, decode(next_actor_id(index + 1, record->generation))));
    }
    return result;
}

Status Scene::set_enabled(bool enabled) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    if (!Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::SetEnabled, 0,
                                    enabled)) {
        return Status::NotReady;
    }
    impl_->enabled = enabled;
    ++impl_->revision;
    return Status::Ok;
}

bool Scene::enabled() const {
    if (!impl_) return false;
    SceneGuard lock(impl_);
    return impl_->alive && impl_->enabled;
}

Status Scene::set_simulation_enabled(bool enabled) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    if (!Corona::push_scene_command(impl_->scene_handle,
                                    Corona::SceneCommandKind::SetSimulationEnabled, 0, enabled)) {
        return Status::NotReady;
    }
    impl_->simulation_enabled = enabled;
    ++impl_->revision;
    return Status::Ok;
}

bool Scene::simulation_enabled() const {
    if (!impl_) return false;
    SceneGuard lock(impl_);
    return impl_->alive && impl_->simulation_enabled;
}

Status Scene::set_active_camera(Camera camera) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    if (!camera.scene_) return Status::InvalidArgument;
    const auto* record = live_camera_record(*impl_, camera.id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;
    if (!Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::SetActiveCamera,
                                    record->handle)) {
        return Status::NotReady;
    }
    impl_->active_camera = record->handle;
    changed(*impl_, "CameraChanged", {}, "active");
    return Status::Ok;
}

Camera Scene::active_camera() const {
    if (!impl_) return Camera{};
    SceneGuard lock(impl_);
    if (!impl_->alive) return Camera{};
    const std::uintptr_t handle = impl_->active_camera;
    if (handle == 0) return Camera{};
    for (std::size_t index = 0; index < impl_->cameras.size(); ++index) {
        const auto& record = impl_->cameras[index];
        if (record && record->alive && record->handle == handle) {
            return Camera(impl_, camera_id_for(index + 1, record->generation));
        }
    }
    return Camera{};
}

std::size_t Scene::actor_count() const {
    if (!impl_) return 0;
    SceneGuard lock(impl_);
    if (!impl_->alive) return 0;
    std::size_t count = 0;
    for (const auto& record : impl_->actors) {
        if (record && record->alive) ++count;
    }
    return count;
}

AssetSummary Scene::assets() const {
    AssetSummary summary;
    if (!impl_) return summary;
    SceneGuard lock(impl_);
    if (!impl_->alive) return summary;
    for (const auto& record : impl_->actors) {
        if (!record || !record->alive) continue;
        switch (asset_state_of(*record)) {
            case AssetState::Ready:
                ++summary.ready;
                break;
            case AssetState::Failed:
                ++summary.failed;
                break;
            default:
                ++summary.loading;
                break;
        }
    }
    return summary;
}

Result<TriggerId> Scene::create_trigger(const Actor& target, float radius, std::string name) {
    if (!impl_) return Status::ShuttingDown;
    if (!std::isfinite(radius) || radius < 0.0f) return Status::InvalidArgument;
    if (!target) return Status::StaleHandle;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    if (live_record(*impl_, target.id_) == nullptr) return Status::StaleHandle;
    auto record = std::make_unique<detail::TriggerRecord>();
    record->id = impl_->next_trigger_id++;
    record->name = std::move(name);
    record->target = target.id_;
    record->radius = radius;
    const TriggerId id = record->id;
    impl_->triggers.push_back(std::move(record));
    return id;
}

Status Scene::destroy_trigger(TriggerId id) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_);
    const auto found = std::find_if(
        impl_->triggers.begin(), impl_->triggers.end(),
        [id](const auto& trigger) { return trigger && trigger->id == id; });
    if (found == impl_->triggers.end()) return Status::NotFound;
    impl_->triggers.erase(found);
    return Status::Ok;
}

std::vector<TriggerEvent> Scene::poll_triggers(const Actor& observer) {
    std::vector<TriggerEvent> events;
    if (!impl_ || !observer) return events;
    SceneGuard lock(impl_);
    const auto* observer_record = live_record(*impl_, observer.id_);
    if (observer_record == nullptr) return events;
    const auto observer_view =
        Corona::SharedDataHub::instance().transform_view(observer_record->transform_handle);
    if (!observer_view) return events;
    const ktm::fvec3 point = observer_view->position;
    for (const auto& trigger : impl_->triggers) {
        if (!trigger) continue;
        const auto* target = live_record(*impl_, trigger->target);
        if (target == nullptr) continue;
        const auto target_view =
            Corona::SharedDataHub::instance().transform_view(target->transform_handle);
        if (!target_view) continue;
        const auto offset = point - target_view->position;
        const float distance = std::sqrt(offset.x * offset.x + offset.y * offset.y +
                                         offset.z * offset.z);
        const bool inside = distance <= trigger->radius;
        if (inside == trigger->inside) continue;
        trigger->inside = inside;
        events.push_back(TriggerEvent{trigger->id, trigger->name, target->guid, inside});
    }
    return events;
}

Aabb Scene::bounds() const {
    Aabb result;
    if (!impl_) return result;
    SceneGuard lock(impl_);
    if (!impl_->alive) return result;
    bool first = true;
    for (const auto& actor : actors()) {
        const auto box = actor.bounds();
        if (box.min.x == 0.0f && box.min.y == 0.0f && box.min.z == 0.0f &&
            box.max.x == 0.0f && box.max.y == 0.0f && box.max.z == 0.0f) {
            continue;
        }
        if (first) {
            result = box;
            first = false;
        } else {
            result.min.x = std::min(result.min.x, box.min.x);
            result.min.y = std::min(result.min.y, box.min.y);
            result.min.z = std::min(result.min.z, box.min.z);
            result.max.x = std::max(result.max.x, box.max.x);
            result.max.y = std::max(result.max.y, box.max.y);
            result.max.z = std::max(result.max.z, box.max.z);
        }
    }
    return result;
}

// ============================================================================
// Actor
// ============================================================================

Actor::Actor(std::shared_ptr<Scene::Impl> scene, ActorId id)
    : scene_(std::move(scene)), id_(id) {}

Actor::operator bool() const {
    if (!scene_) return false;
    SceneGuard lock(scene_);
    return live_record(*scene_, id_) != nullptr;
}

ActorId Actor::id() const { return id_; }

std::string Actor::name() const {
    if (!scene_) return {};
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    return record ? record->name : std::string{};
}

std::string Actor::model_path() const {
    if (!scene_) return std::string{};
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    return record ? record->model_path : std::string{};
}

std::string Actor::guid() const {
    if (!scene_) return {};
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    return record ? record->guid : std::string{};
}

Transform Actor::transform() const {
    if (!scene_) return Transform{};
    SceneGuard lock(scene_);
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->transform_handle == 0) return Transform{};

    const auto view = Corona::SharedDataHub::instance().transform_view(record->transform_handle);
    if (!view) return Transform{};
    Transform result;
    result.position = view->position;
    result.rotation = EulerRadians{view->euler_rotation.x, view->euler_rotation.y,
                                   view->euler_rotation.z};
    result.scale = view->scale;
    return result;
}

Status Actor::set_transform(const Transform& transform) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->transform_handle == 0) return Status::StaleHandle;
    push_transform(*record, transform);
    changed(*scene_, "ActorPropertyChanged", record->guid, "transform");
    return Status::Ok;
}

ktm::fmat4x4 Actor::matrix() const {
    if (!scene_) return ktm::fmat4x4::from_eye();
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->transform_handle == 0) return ktm::fmat4x4::from_eye();

    const auto view = Corona::SharedDataHub::instance().transform_view(record->transform_handle);
    if (!view) return ktm::fmat4x4::from_eye();
    return view->compute_matrix();
}

Status Actor::set_matrix(const ktm::fmat4x4& matrix) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->transform_handle == 0) return Status::StaleHandle;

    std::array<float, 16> values{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            values[static_cast<std::size_t>(column * 4 + row)] = matrix[column][row];
        }
    }
    Corona::TransformUpdateCommand command{};
    command.transform_handle = record->transform_handle;
    command.fields = Corona::TransformField::Matrix;
    command.matrix = values;
    command.position = ktm::fvec3{values[12], values[13], values[14]};
    Corona::SharedDataHub::instance().enqueue_transform_update(command);
    changed(*scene_, "ActorPropertyChanged", record->guid, "transform");
    return Status::Ok;
}

bool Actor::visible() const {
    if (!scene_) return false;
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->optics_handle == 0) return false;
    const auto view = Corona::optics_view(record->optics_handle, record->visible);
    return view ? view->visible : record->visible;
}

Status Actor::set_visible(bool visible) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->optics_handle == 0) return Status::StaleHandle;
    push_visibility(*record, visible);
    changed(*scene_, "ActorPropertyChanged", record->guid, "visible");
    return Status::Ok;
}

std::uint32_t Actor::material_count() const {
    if (!scene_) return 0;
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    return record == nullptr ? 0 : static_cast<std::uint32_t>(record->materials.size());
}

MaterialState Actor::material(std::uint32_t index) const {
    MaterialState state;
    if (!scene_) return state;
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || index >= record->materials.size()) return state;

    const auto& override_row = record->materials[index];
    state.name = override_row.name;
    if (override_row.base_color) state.base_color = *override_row.base_color;
    if (override_row.emissive) state.emissive = *override_row.emissive;
    if (override_row.specular_color) state.specular_color = *override_row.specular_color;
    if (override_row.metallic) state.metallic = *override_row.metallic;
    if (override_row.roughness) state.roughness = *override_row.roughness;
    if (override_row.transmission) state.transmission = *override_row.transmission;
    if (override_row.anisotropic) state.anisotropic = *override_row.anisotropic;
    if (override_row.double_sided) state.double_sided = *override_row.double_sided;
    if (override_row.ior) state.ior = *override_row.ior;
    if (override_row.specular_factor) state.specular_factor = *override_row.specular_factor;
    if (override_row.normal_scale) state.normal_scale = *override_row.normal_scale;
    if (override_row.occlusion_strength) state.occlusion_strength = *override_row.occlusion_strength;
    if (override_row.clearcoat) state.clearcoat = *override_row.clearcoat;
    if (override_row.clearcoat_roughness) {
        state.clearcoat_roughness = *override_row.clearcoat_roughness;
    }
    if (override_row.unlit) state.unlit = *override_row.unlit;
    return state;
}

std::vector<MaterialOverride> Actor::material_overrides() const {
    if (!scene_) return {};
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    return record == nullptr ? std::vector<MaterialOverride>{} : record->materials;
}

Status Actor::set_material_overrides(std::span<const MaterialOverride> overrides) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->optics_handle == 0) return Status::StaleHandle;
    record->materials.assign(overrides.begin(), overrides.end());
    push_materials(*record, record->materials);
    changed(*scene_, "ActorPropertyChanged", record->guid, "materials");
    return Status::Ok;
}

Aabb Actor::bounds() const {
    if (!scene_) return Aabb{};
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->geometry_handle == 0) return Aabb{};

    // Published scene metadata first: it is the only AABB an external thread may read.
    if (const auto row = Corona::SharedDataHub::instance().geometry_scene_row(record->geometry_handle)) {
        if (row->model_node_bounds) {
            const auto& values = *row->model_node_bounds;
            return Aabb{ktm::fvec3{values[0], values[1], values[2]},
                        ktm::fvec3{values[3], values[4], values[5]}};
        }
        if (row->model_id != 0) {
            auto scene = Corona::Resource::ResourceManager::get_instance()
                             .try_acquire_read_nowait<Corona::Resource::Scene>(row->model_id);
            if (scene) {
                const auto box = scene->get_scene_aabb();
                return Aabb{ktm::fvec3{box.min[0], box.min[1], box.min[2]},
                            ktm::fvec3{box.max[0], box.max[1], box.max[2]}};
            }
        }
    }
    return Aabb{};
}

AssetState Actor::asset_state() const {
    if (!scene_) return AssetState::Failed;
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr) return AssetState::Failed;
    return asset_state_of(*record);
}

namespace {

/// The player lives on the geometry component and is never replaced, so copying the shared_ptr
/// under the scene lock keeps it alive for the caller even if the actor is destroyed right after.
/// Callers must hold `state.mutex`.
std::shared_ptr<Corona::Resource::AnimationPlayer> live_animation_player(detail::SceneState& state,
                                                                        ActorId id) {
    auto* record = live_record(state, id);
    if (record == nullptr || record->geometry_handle == 0) return nullptr;
    return Corona::find_animation_player(record->geometry_handle);
}

/// `AnimationPlayer` reports preconditions as `std::invalid_argument` with a fixed code string.
Status animation_status_from(const std::invalid_argument& error) {
    const std::string_view what{error.what()};
    if (what == "ANIMATION_NOT_READY") return Status::NotReady;
    if (what == "ANIMATION_NOT_FOUND") return Status::NotFound;
    if (what == "ACTOR_HAS_NO_ANIMATION") return Status::Unsupported;
    if (what == "AMBIGUOUS_ANIMATION" || what == "ANIMATION_SOURCE_REMOVAL_PENDING" ||
        what == "ANIMATION_IN_USE") {
        return Status::InvalidArgument;
    }
    return Status::Internal;
}

}  // namespace

AnimationState Actor::animation_state() const {
    AnimationState state;
    if (!scene_) {
        state.load_status = "none";
        return state;
    }
    std::shared_ptr<Corona::Resource::AnimationPlayer> player;
    {
        SceneGuard lock(scene_);
        player = live_animation_player(*scene_, id_);
    }
    if (!player) {
        state.load_status = "none";
        return state;
    }
    const auto snapshot = player->snapshot();
    state.clips.reserve(snapshot.clips.size());
    for (const auto& clip : snapshot.clips) {
        state.clips.push_back({clip.id, clip.name, clip.duration_seconds});
    }
    state.current_clip = snapshot.current;
    state.target_clip = snapshot.target;
    state.time_seconds = snapshot.time_seconds;
    state.transition_weight = snapshot.transition_weight;
    state.speed_scale = snapshot.speed_scale;
    state.paused = snapshot.paused;
    state.loop = snapshot.loop;
    state.finished = snapshot.finished;
    state.load_status = snapshot.load_status.empty() ? "loading" : snapshot.load_status;
    state.load_error = snapshot.load_error;
    return state;
}

Status Actor::play_animation(std::string_view clip, float blend_seconds) {
    if (!scene_) return Status::ShuttingDown;
    if (clip.empty() || !std::isfinite(blend_seconds) || blend_seconds < 0.0f) {
        return Status::InvalidArgument;
    }
    std::shared_ptr<Corona::Resource::AnimationPlayer> player;
    {
        SceneGuard lock(scene_);
        player = live_animation_player(*scene_, id_);
        if (!player) {
            return live_record(*scene_, id_) == nullptr ? Status::StaleHandle : Status::NotFound;
        }
    }
    try {
        player->request_switch(clip, blend_seconds);
    } catch (const std::invalid_argument& error) {
        return animation_status_from(error);
    } catch (const std::exception&) {
        return Status::Internal;
    }
    notify_if_live(*scene_, id_, "animation");
    return Status::Ok;
}

Status Actor::stop_animation() {
    if (!scene_) return Status::ShuttingDown;
    std::shared_ptr<Corona::Resource::AnimationPlayer> player;
    {
        SceneGuard lock(scene_);
        player = live_animation_player(*scene_, id_);
        if (!player) return live_record(*scene_, id_) == nullptr ? Status::StaleHandle : Status::NotFound;
    }
    player->stop();
    notify_if_live(*scene_, id_, "animation");
    return Status::Ok;
}

Status Actor::set_animation_speed(float speed) {
    if (!std::isfinite(speed) || speed < 0.0f) return Status::InvalidArgument;
    if (!scene_) return Status::ShuttingDown;
    std::shared_ptr<Corona::Resource::AnimationPlayer> player;
    {
        SceneGuard lock(scene_);
        player = live_animation_player(*scene_, id_);
        if (!player) return live_record(*scene_, id_) == nullptr ? Status::StaleHandle : Status::NotFound;
    }
    player->set_speed(speed);
    notify_if_live(*scene_, id_, "animation");
    return Status::Ok;
}

Status Actor::set_animation_loop(bool loop) {
    if (!scene_) return Status::ShuttingDown;
    std::shared_ptr<Corona::Resource::AnimationPlayer> player;
    {
        SceneGuard lock(scene_);
        player = live_animation_player(*scene_, id_);
        if (!player) return live_record(*scene_, id_) == nullptr ? Status::StaleHandle : Status::NotFound;
    }
    player->set_loop(loop);
    notify_if_live(*scene_, id_, "animation");
    return Status::Ok;
}

Status Actor::pause_animation(bool paused) {
    if (!scene_) return Status::ShuttingDown;
    std::shared_ptr<Corona::Resource::AnimationPlayer> player;
    {
        SceneGuard lock(scene_);
        player = live_animation_player(*scene_, id_);
        if (!player) {
            return live_record(*scene_, id_) == nullptr ? Status::StaleHandle : Status::NotFound;
        }
    }
    try {
        player->set_paused(paused);
    } catch (const std::invalid_argument& error) {
        return animation_status_from(error);
    } catch (const std::exception&) {
        return Status::Internal;
    }
    notify_if_live(*scene_, id_, "animation");
    return Status::Ok;
}

bool Actor::has_body() const {
    if (!scene_) return false;
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    return record != nullptr && record->mechanics_handle != 0;
}

MechanicsState Actor::mechanics() const {
    MechanicsState state;
    if (!scene_) return state;
    SceneGuard lock(scene_);
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->mechanics_handle == 0) return state;
    const auto row = Corona::mechanics_view(record->mechanics_handle);
    if (!row) return record->initial_mechanics.value_or(state);
    record->initial_mechanics.reset();
    state.body = to_sdk_body_type(row->body_type);
    state.mass = row->mass;
    state.restitution = row->restitution;
    state.damping = row->damping;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        state.lock_linear[axis] = (row->linear_lock_mask & (1u << axis)) != 0;
        state.lock_angular[axis] = (row->angular_lock_mask & (1u << axis)) != 0;
    }
    return state;
}

Status Actor::set_mechanics(const MechanicsState& state) {
    if (!scene_) return Status::ShuttingDown;
    Corona::EntityId handle = 0;
    {
        SceneGuard lock(scene_);
        const auto* record = live_record(*scene_, id_);
        if (record == nullptr) return Status::StaleHandle;
        handle = record->mechanics_handle;
    }
    if (handle == 0) return Status::NotFound;
    if (!std::isfinite(state.mass) || state.mass <= 0.0f || !std::isfinite(state.restitution) ||
        !std::isfinite(state.damping) || state.restitution < 0.0f || state.damping < 0.0f) {
        return Status::InvalidArgument;
    }

    Corona::MechanicsUpdateCommand command{};
    command.mechanics_handle = handle;
    command.fields = Corona::MechanicsField::All;
    command.mass = state.mass;
    command.restitution = state.restitution;
    command.damping = state.damping;
    command.body_type = to_engine_body_type(state.body);
    command.linear_lock_mask = pack_axis_lock(state.lock_linear);
    command.angular_lock_mask = pack_axis_lock(state.lock_angular);
    SceneGuard lock(scene_);
    const auto* record = live_record(*scene_, id_);
    if (!record) return Status::StaleHandle;
    Corona::MechanicsCommandChannel::instance().write(command);
    changed(*scene_, "ActorPropertyChanged", record->guid, "mechanics");
    return Status::Ok;
}

Status Actor::set_foot_plant(std::string_view bone, int chain_length, float damping,
                             float weight_decay) {
    if (!scene_) return Status::ShuttingDown;
    return edit_foot_plant(*scene_, id_, bone, chain_length, damping, weight_decay, false);
}

Status Actor::clear_foot_plant(std::string_view bone) {
    if (!scene_) return Status::ShuttingDown;
    return edit_foot_plant(*scene_, id_, bone, 0, 0.0f, 0.0f, true);
}

Status Actor::move(const MoveInput& input) {
    if (!scene_) return Status::ShuttingDown;
    if (!std::isfinite(input.dt) || input.dt <= 0.0f || input.dt > 0.05f) {
        return Status::InvalidArgument;
    }
    if (!std::isfinite(input.velocity.x) || !std::isfinite(input.velocity.y) ||
        !std::isfinite(input.velocity.z) || std::abs(input.velocity.x) > 24.0f ||
        std::abs(input.velocity.y) > 24.0f || std::abs(input.velocity.z) > 24.0f) {
        return Status::InvalidArgument;
    }
    if (input.turn && !std::isfinite(input.facing)) return Status::InvalidArgument;

    std::uintptr_t actor_handle = 0;
    std::uintptr_t camera_handle = 0;
    std::shared_ptr<detail::MoveStateCell> cell;
    {
        SceneGuard lock(scene_);
        const auto* record = live_record(*scene_, id_);
        if (record == nullptr) return Status::StaleHandle;
        actor_handle = record->actor_handle;
        cell = record->move_state;
        // `SceneState::active_camera` mirrors the engine handle, not the SDK CameraId bits.
        const std::uintptr_t active = scene_->active_camera;
        if (active != 0) {
            for (const auto& candidate : scene_->cameras) {
                if (candidate && candidate->alive && candidate->handle == active) {
                    camera_handle = active;
                    break;
                }
            }
        }
        if (camera_handle == 0) return Status::NotFound;
    }
    if (!cell) return Status::Internal;

    auto* manager = Corona::Kernel::KernelContext::instance().system_manager();
    if (manager == nullptr) return Status::Unsupported;
    auto mechanics = std::dynamic_pointer_cast<Corona::Systems::MechanicsSystem>(
        manager->get_system("Mechanics"));
    if (!mechanics) return Status::Unsupported;

    Corona::Systems::MechanicsSystem::MeshMoveCommand command{};
    command.actor = actor_handle;
    command.camera = camera_handle;
    command.velocity = {input.velocity.x, input.velocity.y, input.velocity.z};
    command.dt = input.dt;
    command.jump = input.jump;
    command.turn = input.turn;
    command.facing = input.facing;

    {
        std::lock_guard lock(cell->mutex);
        cell->state.in_flight = true;
    }
    const bool accepted = mechanics->submit_mesh_move(
        command, [cell](Corona::Systems::MechanicsSystem::MeshMoveEvent event) {
            std::lock_guard lock(cell->mutex);
            auto& state = cell->state;
            state.in_flight = false;
            if (event.status.empty()) {
                // Rejected duplicate: keep the last completed pose/status.
                return;
            }
            state.valid = event.status == "success";
            state.status = move_status_from(event.status);
            if (!state.valid) {
                // Expired/superseded/unavailable must not teleport the actor back
                // to the origin; keep the last completed pose as the display state.
                return;
            }
            state.position = ktm::fvec3{event.position[0], event.position[1], event.position[2]};
            state.normal = ktm::fvec3{event.normal[0], event.normal[1], event.normal[2]};
            state.rotation = ktm::fvec3{event.rotation[0], event.rotation[1], event.rotation[2]};
            state.grounded = event.grounded;
            state.ceiling = event.ceiling;
            state.collided = event.collided;
        });
    if (!accepted) {
        std::lock_guard lock(cell->mutex);
        cell->state.in_flight = false;
        return Status::NotReady;
    }
    return Status::Ok;
}

MoveState Actor::move_state() const {
    if (!scene_) return MoveState{};
    std::shared_ptr<detail::MoveStateCell> cell;
    {
        SceneGuard lock(scene_);
        const auto* record = live_record(*scene_, id_);
        if (record == nullptr) return MoveState{};
        cell = record->move_state;
    }
    if (!cell) return MoveState{};
    std::lock_guard lock(cell->mutex);
    return cell->state;
}

Status Actor::set_name(std::string_view name) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_record(*scene_, id_);
    if (record == nullptr) return Status::StaleHandle;
    record->name = std::string{name};
    changed(*scene_, "ActorPropertyChanged", record->guid, "name");
    return Status::Ok;
}

Result<ScreenshotId> Scene::request_screenshot(const ScreenshotDesc& desc) {
    if (!impl_) return Status::ShuttingDown;
    if (desc.path.empty() || desc.path.find('\0') != std::string::npos) {
        return Status::InvalidArgument;
    }

    std::uintptr_t camera_handle = 0;
    {
        SceneGuard lock(impl_);
        if (!impl_->alive) return Status::ShuttingDown;
        if (desc.camera.bits != 0) {
            const auto* camera = live_camera_record(*impl_, desc.camera);
            if (camera == nullptr || camera->handle == 0) return Status::NotFound;
            camera_handle = camera->handle;
        } else {
            const auto active = impl_->active_camera;
            for (const auto& camera : impl_->cameras) {
                if (camera && camera->alive && camera->handle == active) {
                    camera_handle = active;
                    break;
                }
            }
            if (camera_handle == 0) return Status::NotFound;
        }
    }

    auto capture = Dispatch::make_reply<bool>();
    Corona::OpticsScreenshotCommand command{};
    command.camera_handle = camera_handle;
    command.file_path = desc.path;
    command.reply = capture;
    command.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    command.render_frames = desc.render_frames;
    command.warmup_frames = desc.warmup_frames;
    command.timings_path = desc.timings_path;

    std::uint64_t bits = 0;
    {
        SceneGuard lock(impl_);
        if (!impl_->alive) return Status::ShuttingDown;
        auto record = std::make_unique<detail::ScreenshotRecord>();
        record->path = desc.path;
        record->capture = capture;
        const std::uint64_t index = impl_->screenshots.size() + 1;
        bits = make_handle(static_cast<std::uint32_t>(index), 1);
        impl_->screenshots.push_back(std::move(record));
        ++impl_->revision;
    }

    // Queue after the record exists: an immediate rejection (bad camera/deadline) still has a
    // state cell to answer through.
    command.required_transform_sequence =
        Corona::SharedDataHub::instance().transform_progress().submitted();
    (void)Dispatch::submit(Corona::OpticsScreenshotCommandChannel::instance().commands(),
                                   std::move(command));
    return ScreenshotId{bits};
}

ScreenshotState Scene::screenshot_state(ScreenshotId id) const {
    ScreenshotState state;
    if (!impl_ || id.bits == 0) {
        state.status = Status::StaleHandle;
        return state;
    }
    SceneGuard lock(impl_);
    if (!impl_->alive) {
        state.status = Status::ShuttingDown;
        return state;
    }
    const auto index = static_cast<std::uint32_t>(id.bits & 0xffffffffu);
    const auto generation = static_cast<std::uint32_t>(id.bits >> 32);
    if (index == 0 || index > impl_->screenshots.size()) {
        state.status = Status::StaleHandle;
        return state;
    }
    auto& record = impl_->screenshots[index - 1];
    if (!record || record->generation != generation) {
        state.status = Status::StaleHandle;
        return state;
    }
    if (!record->done && record->capture && record->capture->ready()) {
        record->ok = record->capture->peek().value_or(false);
        record->done = true;
    }
    state.done = record->done;
    state.ok = record->ok;
    state.path = record->path;
    state.status = record->done ? (record->ok ? Status::Ok : Status::Internal)
                                : Status::NotReady;
    return state;
}

}  // namespace Corona::Sdk
