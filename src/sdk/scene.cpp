#include <corona/sdk/scene.h>

#include <corona/ecs/structural_commands.h>
#include <corona/resource/model_import_options.h>
#include <corona/resource/resource_manager.h>
#include <corona/resource/types/scene.h>
#include <corona/sdk/engine.h>
#include <corona/shared_data_hub.h>
#include <corona/systems/geometry/scene_commands.h>
#include <corona/systems/optics/material_source.h>
#include <corona/systems/optics/optics_commands.h>

#include <algorithm>
#include <filesystem>
#include <atomic>
#include <cmath>
#include <cstdio>

#include "scene_state.h"

namespace Corona::Sdk {

namespace {

std::uint64_t next_actor_id(std::size_t index, std::uint32_t generation) {
    // index is 1-based so that a zero handle stays invalid.
    return make_handle(static_cast<std::uint32_t>(index), generation);
}

ActorId decode(std::uint64_t bits) { return ActorId{bits}; }

AssetState asset_state_of(const detail::ActorRecord& record) {
    if (record.geometry_handle == 0) return AssetState::Failed;
    const auto* geometry = Corona::find_geometry(record.geometry_handle);
    if (geometry == nullptr) return AssetState::Failed;
    switch (geometry->gpu_build_state) {
        case GeometryDevice::GpuBuildState::Failed:
            return AssetState::Failed;
        case GeometryDevice::GpuBuildState::Ready:
            return AssetState::Ready;
        default:
            break;
    }
    if (Corona::SharedDataHub::instance().geometry_scene_row(record.geometry_handle)) {
        return AssetState::Loading;
    }
    return AssetState::Queued;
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

std::string mint_guid() {
    static std::atomic<std::uint64_t> counter{1};
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "sdk-%016llx",
                  static_cast<unsigned long long>(counter.fetch_add(1)));
    return buffer;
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
    // One command carrying the whole TRS: three separate commands would coalesce and lose two.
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
    Corona::OpticsCommandChannel::instance().commands().push(command);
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
        target.ior = source.ior;
        target.specular_factor = source.specular_factor;
        target.normal_scale = source.normal_scale;
        target.occlusion_strength = source.occlusion_strength;
        target.clearcoat = source.clearcoat;
        target.clearcoat_roughness = source.clearcoat_roughness;
        target.unlit = source.unlit;
        result.push_back(std::move(target));
    }
    return result;
}

void push_materials(detail::ActorRecord& record, const std::vector<MaterialOverride>& overrides) {
    if (record.optics_handle == 0) return;
    Corona::OpticsUpdateCommand command{};
    command.optics_handle = record.optics_handle;
    command.fields = Corona::OpticsField::MaterialOverrides;
    command.material_overrides =
        std::make_shared<const Corona::Materials::Overrides>(to_engine_overrides(overrides));
    Corona::OpticsCommandChannel::instance().commands().push(command);
}

}  // namespace

Scene::Scene(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

Scene::operator bool() const noexcept {
    return impl_ != nullptr && impl_->alive && impl_->scene_handle != 0;
}

std::string Scene::name() const { return impl_ ? impl_->name : std::string{}; }

std::uint64_t Scene::revision() const { return impl_ ? impl_->revision : 0; }

Status Scene::set_name(std::string_view name) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    impl_->name = std::string{name};
    ++impl_->revision;
    return Status::Ok;
}

Result<ModelId> Scene::import_model(std::string_view path, const GeometryDesc& desc) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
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
    auto& record = impl_->models[uid];
    record.uid = uid;
    ++record.references;
    // Pinned while anyone holds the handle: an evicted resource would make later LOD
    // rebuilds fail silently.
    manager.pin(uid);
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
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    if (model.bits == 0) return Status::InvalidArgument;
    const auto found = impl_->models.find(model.bits);
    if (found == impl_->models.end()) return Status::NotFound;

    if (found->second.references > 0) --found->second.references;
    if (found->second.references == 0) {
        Corona::Resource::ResourceManager::get_instance().unpin(model.bits);
        impl_->models.erase(found);
    }
    return Status::Ok;
}

Result<Actor> Scene::create_actor(const ActorDesc& desc) {
    if (!impl_ || !impl_->alive || impl_->scene_handle == 0) return Status::ShuttingDown;

    const std::uint64_t reuse_uid = desc.geometry ? desc.geometry->model_id : 0;
    const std::string model_path =
        (desc.geometry && reuse_uid == 0) ? desc.geometry->model : std::string{};
    const auto options = import_options(desc);

    auto record = std::make_unique<detail::ActorRecord>();

    if (reuse_uid != 0) {
        // 复用已导入的模型：几何直接从共享资源构建，不再导入。
        if (model_state(ModelId{reuse_uid}) != AssetState::Ready) return Status::NotReady;
        Corona::Ecs::CreateModelResourcePayload model_payload{};
        model_payload.value.model_id = reuse_uid;
        record->model_resource_handle =
            Corona::Ecs::request_create_model_resource(std::move(model_payload));
        record->model_uid = reuse_uid;
        ++impl_->models[reuse_uid].references;
    } else {
        record->model_resource_handle =
            Corona::Ecs::request_create_model_resource(Corona::Ecs::CreateModelResourcePayload{});
    }
    if (record->model_resource_handle == 0) return Status::Internal;

    record->transform_handle =
        Corona::Ecs::request_create_transform(Corona::Ecs::CreateTransformPayload{});
    if (record->transform_handle == 0) {
        Corona::Ecs::request_destroy_entity(record->model_resource_handle,
                                            "destroy_model_resource");
        return Status::Internal;
    }

    Corona::Ecs::CreateGeometryPayload geometry_payload{};
    geometry_payload.geometry.transform_handle = record->transform_handle;
    geometry_payload.geometry.model_resource_handle = record->model_resource_handle;
    geometry_payload.geometry.import_options = options;
    // An empty path needs no import; anything else enters the async import of GeometrySystem.
    geometry_payload.geometry.gpu_build_state =
        reuse_uid != 0
            ? GeometryDevice::GpuBuildState::PendingBuild
            : (model_path.empty() ? GeometryDevice::GpuBuildState::Ready
                                  : GeometryDevice::GpuBuildState::PendingImport);
    geometry_payload.model_source.path_utf8 = model_path;
    record->geometry_handle = Corona::Ecs::request_create_geometry(std::move(geometry_payload));
    if (record->geometry_handle == 0) return Status::Internal;

    Corona::Ecs::CreateOpticsPayload optics_payload{};
    optics_payload.optics.geometry_handle = record->geometry_handle;
    record->optics_handle = Corona::Ecs::request_create_optics(std::move(optics_payload));
    if (record->optics_handle == 0) return Status::Internal;

    record->actor_handle = Corona::Ecs::request_create_actor(Corona::Ecs::CreateActorPayload{});
    if (record->actor_handle == 0) return Status::Internal;

    Corona::Ecs::CreateProfilePayload profile_payload{};
    profile_payload.profile.optics_handle = record->optics_handle;
    profile_payload.profile.geometry_handle = 0;
    record->profile_handle = Corona::Ecs::request_create_profile(std::move(profile_payload));
    if (record->profile_handle == 0) return Status::Internal;

    if (auto* profiles = Corona::Ecs::try_get<Corona::Ecs::Profiles>(record->actor_handle)) {
        profiles->handles.push_back(record->profile_handle);
    }
    // GeometrySystem's load/unload path reads the model path and import options off the actor.
    if (auto* path = Corona::Ecs::try_get<Corona::Ecs::ModelPath>(record->actor_handle)) {
        path->value = model_path;
    }
    if (auto* actor_device = Corona::Ecs::try_get<ActorDevice>(record->actor_handle)) {
        actor_device->model_import_options = options;
    }
    // Imported renderer scenes keep their authored units: the streaming budget must not evict
    // them while the async import still reports a zero AABB.
    if (options.scene_geometry) {
        Corona::SharedDataHub::instance().set_pinned(record->actor_handle, true);
    }

    record->materials = desc.materials;
    if (!record->materials.empty()) push_materials(*record, record->materials);

    record->name = desc.name;
    record->guid = desc.guid.empty() ? mint_guid() : desc.guid;
    Corona::SharedDataHub::instance().set_actor_guid(record->actor_handle, record->guid);
    record->alive = true;
    push_transform(*record, desc.transform);

    Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::AddActor,
                               record->actor_handle);

    const std::uint64_t index = impl_->actors.size() + 1;
    const std::uint32_t generation = record->generation;
    impl_->by_guid[record->guid] = next_actor_id(index, generation);
    impl_->actors.push_back(std::move(record));
    ++impl_->revision;

    return Actor(impl_, decode(next_actor_id(index, generation)));
}

Status Scene::destroy_actor(Actor actor) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    if (!actor.scene_) return Status::NotFound;
    auto* record = live_record(*impl_, actor.id_);
    if (record == nullptr) return Status::StaleHandle;

    Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::RemoveActor,
                               record->actor_handle);
    impl_->by_guid.erase(record->guid);

    // A reused model is pinned while any actor references it; the last one releases it.
    if (record->model_uid != 0) {
        const auto model = impl_->models.find(record->model_uid);
        if (model != impl_->models.end() && model->second.references > 0) {
            --model->second.references;
            if (model->second.references == 0) {
                Corona::Resource::ResourceManager::get_instance().unpin(record->model_uid);
                impl_->models.erase(model);
            }
        }
    }

    // Children first: a profile without its optics or geometry is not a usable actor.
    if (record->profile_handle != 0) {
        Corona::Ecs::request_destroy_entity(record->profile_handle, "destroy_profile_component");
    }
    if (record->actor_handle != 0) {
        Corona::Ecs::request_destroy_entity(record->actor_handle, "destroy_actor_component");
    }
    if (record->optics_handle != 0) {
        Corona::Ecs::request_destroy_entity(record->optics_handle, "destroy_optics");
    }
    if (record->geometry_handle != 0) {
        Corona::Ecs::request_destroy_entity(record->geometry_handle, "destroy_geometry");
    }
    if (record->transform_handle != 0) {
        Corona::Ecs::request_destroy_entity(record->transform_handle, "destroy_transform");
    }
    if (record->model_resource_handle != 0) {
        Corona::Ecs::request_destroy_entity(record->model_resource_handle,
                                            "destroy_model_resource");
    }

    record->alive = false;
    ++record->generation;
    ++impl_->revision;
    return Status::Ok;
}

Actor Scene::actor(ActorId id) const {
    if (!impl_ || !impl_->alive || live_record(*impl_, id) == nullptr) return Actor{};
    return Actor(impl_, id);
}

Actor Scene::actor_by_guid(std::string_view guid) const {
    if (!impl_ || !impl_->alive) return Actor{};
    const auto found = impl_->by_guid.find(std::string{guid});
    if (found == impl_->by_guid.end()) return Actor{};
    return actor(decode(found->second));
}

std::vector<Actor> Scene::actors() const {
    std::vector<Actor> result;
    if (!impl_ || !impl_->alive) return result;
    result.reserve(impl_->actors.size());
    for (std::size_t index = 0; index < impl_->actors.size(); ++index) {
        const auto& record = impl_->actors[index];
        if (!record || !record->alive) continue;
        result.push_back(Actor(impl_, decode(next_actor_id(index + 1, record->generation))));
    }
    return result;
}

Status Scene::set_enabled(bool enabled) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::SetEnabled, 0,
                               enabled);
    impl_->enabled = enabled;
    impl_->enabled_mirrored = true;
    ++impl_->revision;
    return Status::Ok;
}

bool Scene::enabled() const {
    if (!impl_ || !impl_->alive) return false;
    if (impl_->enabled_mirrored) return impl_->enabled;
    if (const auto* scene = Corona::find_scene(impl_->scene_handle)) return scene->enabled;
    return true;
}

Status Scene::set_simulation_enabled(bool enabled) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    Corona::push_scene_command(impl_->scene_handle,
                               Corona::SceneCommandKind::SetSimulationEnabled, 0, enabled);
    impl_->simulation_enabled = enabled;
    impl_->simulation_mirrored = true;
    ++impl_->revision;
    return Status::Ok;
}

bool Scene::simulation_enabled() const {
    if (!impl_ || !impl_->alive) return false;
    if (impl_->simulation_mirrored) return impl_->simulation_enabled;
    if (const auto* scene = Corona::find_scene(impl_->scene_handle)) {
        return scene->simulation_enabled;
    }
    return false;
}

Status Scene::set_active_camera(Camera camera) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    if (!camera.scene_) return Status::InvalidArgument;
    const auto* record = live_camera_record(*impl_, camera.id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;
    Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::SetActiveCamera,
                               record->handle);
    impl_->active_camera = record->handle;
    impl_->active_camera_mirrored = true;
    ++impl_->revision;
    return Status::Ok;
}

Camera Scene::active_camera() const {
    if (!impl_ || !impl_->alive) return Camera{};
    std::uintptr_t handle = impl_->active_camera;
    if (!impl_->active_camera_mirrored) {
        const auto* scene = Corona::find_scene(impl_->scene_handle);
        if (scene == nullptr) return Camera{};
        handle = scene->active_camera_handle;
    }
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
    if (!impl_ || !impl_->alive) return 0;
    std::size_t count = 0;
    for (const auto& record : impl_->actors) {
        if (record && record->alive) ++count;
    }
    return count;
}

AssetSummary Scene::assets() const {
    AssetSummary summary;
    if (!impl_ || !impl_->alive) return summary;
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

Aabb Scene::bounds() const {
    Aabb result;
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

Actor::operator bool() const noexcept {
    return scene_ != nullptr && live_record(*scene_, id_) != nullptr;
}

ActorId Actor::id() const { return id_; }

std::string Actor::name() const {
    if (!scene_) return {};
    const auto* record = live_record(*scene_, id_);
    return record ? record->name : std::string{};
}

std::string Actor::guid() const {
    if (!scene_) return {};
    const auto* record = live_record(*scene_, id_);
    return record ? record->guid : std::string{};
}

Transform Actor::transform() const {
    if (!scene_) return Transform{};
    const auto* record = live_record(*scene_, id_);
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
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->transform_handle == 0) return Status::StaleHandle;
    push_transform(*record, transform);
    return Status::Ok;
}

ktm::fmat4x4 Actor::matrix() const {
    if (!scene_) return ktm::fmat4x4::from_eye();
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->transform_handle == 0) return ktm::fmat4x4::from_eye();

    const auto view = Corona::SharedDataHub::instance().transform_view(record->transform_handle);
    if (!view) return ktm::fmat4x4::from_eye();
    return view->compute_matrix();
}

Status Actor::set_matrix(const ktm::fmat4x4& matrix) {
    if (!scene_) return Status::ShuttingDown;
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
    Corona::SharedDataHub::instance().enqueue_transform_update(command);
    return Status::Ok;
}

bool Actor::visible() const {
    if (!scene_) return false;
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->optics_handle == 0) return false;
    const auto view = Corona::optics_view(record->optics_handle);
    return view ? view->visible : false;
}

Status Actor::set_visible(bool visible) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->optics_handle == 0) return Status::StaleHandle;
    push_visibility(*record, visible);
    return Status::Ok;
}

std::uint32_t Actor::material_count() const {
    if (!scene_) return 0;
    const auto* record = live_record(*scene_, id_);
    return record == nullptr ? 0 : static_cast<std::uint32_t>(record->materials.size());
}

MaterialState Actor::material(std::uint32_t index) const {
    MaterialState state;
    if (!scene_) return state;
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || index >= record->materials.size()) return state;

    const auto& override_row = record->materials[index];
    state.name = override_row.name;
    if (override_row.base_color) state.base_color = *override_row.base_color;
    if (override_row.emissive) state.emissive = *override_row.emissive;
    if (override_row.specular_color) state.specular_color = *override_row.specular_color;
    if (override_row.metallic) state.metallic = *override_row.metallic;
    if (override_row.roughness) state.roughness = *override_row.roughness;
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
    const auto* record = live_record(*scene_, id_);
    return record == nullptr ? std::vector<MaterialOverride>{} : record->materials;
}

Status Actor::set_material_overrides(std::span<const MaterialOverride> overrides) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->optics_handle == 0) return Status::StaleHandle;
    record->materials.assign(overrides.begin(), overrides.end());
    push_materials(*record, record->materials);
    return Status::Ok;
}

Aabb Actor::bounds() const {
    if (!scene_) return Aabb{};
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || record->geometry_handle == 0) return Aabb{};

    // Published scene metadata first: it is the only AABB an external thread may read.
    if (const auto row = Corona::SharedDataHub::instance().geometry_scene_row(record->geometry_handle)) {
        if (row->model_node_bounds) {
            const auto& values = *row->model_node_bounds;
            return Aabb{ktm::fvec3{values[0], values[1], values[2]},
                        ktm::fvec3{values[3], values[4], values[5]}};
        }
        if (const auto* resource = Corona::find_model_resource(row->model_resource_handle)) {
            if (resource->model_id != 0) {
                auto scene = Corona::Resource::ResourceManager::get_instance()
                                 .try_acquire_read_nowait<Corona::Resource::Scene>(
                                     resource->model_id);
                if (scene) {
                    const auto box = scene->get_scene_aabb();
                    return Aabb{ktm::fvec3{box.min[0], box.min[1], box.min[2]},
                                ktm::fvec3{box.max[0], box.max[1], box.max[2]}};
                }
            }
        }
    }
    return Aabb{};
}

AssetState Actor::asset_state() const {
    if (!scene_) return AssetState::Failed;
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr) return AssetState::Failed;
    return asset_state_of(*record);
}

Status Actor::set_name(std::string_view name) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_record(*scene_, id_);
    if (record == nullptr) return Status::StaleHandle;
    record->name = std::string{name};
    ++scene_->revision;
    return Status::Ok;
}

}  // namespace Corona::Sdk