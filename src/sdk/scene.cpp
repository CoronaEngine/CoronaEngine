#include <corona/sdk/engine.h>

#include <corona/ecs/structural_commands.h>
#include <corona/resource/model_import_options.h>
#include <corona/systems/optics/material_source.h>
#include <corona/systems/optics/optics_commands.h>
#include <corona/sdk/actor.h>
#include <corona/sdk/scene.h>

#include <atomic>
#include <cstdio>

#include "scene_state.h"

namespace Corona::Sdk {

namespace {

std::uint64_t next_actor_id(std::size_t index, std::uint32_t generation) {
    // index is 1-based so that a zero handle stays invalid.
    return make_handle(static_cast<std::uint32_t>(index), generation);
}

ActorId decode(std::uint64_t bits) { return ActorId{bits}; }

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

void push_visibility(detail::ActorRecord& record, bool visible) {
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
    Corona::OpticsUpdateCommand command{};
    command.optics_handle = record.optics_handle;
    command.fields = Corona::OpticsField::MaterialOverrides;
    command.material_overrides =
        std::make_shared<const Corona::Materials::Overrides>(to_engine_overrides(overrides));
    Corona::OpticsCommandChannel::instance().commands().push(command);
}

}  // namespace

// ============================================================================
// Scene
// ============================================================================

Scene::Scene(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

Scene::operator bool() const noexcept {
    return impl_ != nullptr && impl_->alive && impl_->scene != nullptr;
}

std::string Scene::name() const { return impl_ ? impl_->name : std::string{}; }

std::uint64_t Scene::revision() const { return impl_ ? impl_->revision : 0; }

Result<Actor> Scene::create_actor(const ActorDesc& desc) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;

    auto record = std::make_unique<detail::ActorRecord>();
    const std::string model = desc.geometry ? desc.geometry->model : std::string{};
    record->geometry = std::make_unique<Corona::API::Geometry>(model, import_options(desc));
    if (!record->geometry->is_valid()) return Status::Internal;

    const auto& transform = desc.transform;
    record->geometry->set_transform(
        {transform.position.x, transform.position.y, transform.position.z},
        {transform.rotation.pitch, transform.rotation.yaw, transform.rotation.roll},
        {transform.scale.x, transform.scale.y, transform.scale.z});

    Corona::Ecs::CreateOpticsPayload optics_payload{};
    optics_payload.optics.geometry_handle = record->geometry->get_handle();
    record->optics_handle = Corona::Ecs::request_create_optics(std::move(optics_payload));
    if (record->optics_handle == 0) return Status::Internal;
    push_visibility(*record, desc.visible);
    record->materials = desc.materials;
    if (!record->materials.empty()) push_materials(*record, record->materials);

    record->actor = std::make_unique<Corona::API::Actor>();
    if (!record->actor->is_valid()) return Status::Internal;

    Corona::API::Actor::Profile profile{};
    profile.geometry = record->geometry.get();
    // The optics entity is created directly above so the SDK owns its handle; the profile only
    // carries the geometry anchor.
    profile.optics = nullptr;
    if (record->actor->add_profile(profile) == nullptr) return Status::Internal;

    record->name = desc.name;
    record->guid = desc.guid.empty() ? mint_guid() : desc.guid;
    record->actor->set_actor_guid(record->guid);
    record->alive = true;

    impl_->scene->add_actor(record->actor.get());
    impl_->actors.push_back(std::move(record));
    const std::uint64_t index = impl_->actors.size();
    impl_->by_guid[impl_->actors.back()->guid] = index;
    ++impl_->revision;

    const auto id = decode(next_actor_id(index, impl_->actors.back()->generation));
    return Actor(impl_, id);
}

Status Scene::destroy_actor(Actor actor) {
    if (!impl_ || !impl_->alive || !actor.scene_) return Status::ShuttingDown;
    auto* record = live_record(*impl_, actor.id_);
    if (record == nullptr) return Status::StaleHandle;

    impl_->scene->remove_actor(record->actor.get());
    impl_->by_guid.erase(record->guid);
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
    const std::uint64_t index = found->second;
    if (index == 0 || index > impl_->actors.size()) return Actor{};
    const auto& record = impl_->actors[index - 1];
    if (!record || !record->alive) return Actor{};
    return Actor(impl_, decode(next_actor_id(index, record->generation)));
}

std::vector<Actor> Scene::actors() const {
    std::vector<Actor> result;
    if (!impl_) return result;
    for (std::size_t i = 0; i < impl_->actors.size(); ++i) {
        const auto& record = impl_->actors[i];
        if (!record || !record->alive) continue;
        result.push_back(Actor(impl_, decode(next_actor_id(i + 1, record->generation))));
    }
    return result;
}

std::size_t Scene::actor_count() const {
    if (!impl_) return 0;
    std::size_t count = 0;
    for (const auto& record : impl_->actors) {
        if (record && record->alive) ++count;
    }
    return count;
}

Aabb Scene::bounds() const {
    if (!impl_ || !impl_->scene) return Aabb{};
    const auto values = impl_->scene->get_aabb();
    return Aabb{ktm::fvec3{values[0], values[1], values[2]},
                ktm::fvec3{values[3], values[4], values[5]}};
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
    if (record == nullptr || !record->geometry) return Transform{};

    const auto position = record->geometry->get_position();
    const auto rotation = record->geometry->get_rotation();
    const auto scale = record->geometry->get_scale();
    Transform result;
    result.position = ktm::fvec3{position[0], position[1], position[2]};
    result.rotation = EulerRadians{rotation[0], rotation[1], rotation[2]};
    result.scale = ktm::fvec3{scale[0], scale[1], scale[2]};
    return result;
}

Status Actor::set_transform(const Transform& transform) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || !record->geometry) return Status::StaleHandle;
    record->geometry->set_transform(
        {transform.position.x, transform.position.y, transform.position.z},
        {transform.rotation.pitch, transform.rotation.yaw, transform.rotation.roll},
        {transform.scale.x, transform.scale.y, transform.scale.z});
    return Status::Ok;
}

ktm::fmat4x4 Actor::matrix() const {
    if (!scene_) return ktm::fmat4x4::from_eye();
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || !record->geometry) return ktm::fmat4x4::from_eye();
    const auto values = record->geometry->get_matrix();
    ktm::fmat4x4 result = ktm::fmat4x4::from_eye();
    // The API returns a column-major 16-float array.
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            result[column][row] = values[static_cast<std::size_t>(column * 4 + row)];
        }
    }
    return result;
}

Status Actor::set_matrix(const ktm::fmat4x4& matrix) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_record(*scene_, id_);
    if (record == nullptr || !record->geometry) return Status::StaleHandle;
    std::array<float, 16> values{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            values[static_cast<std::size_t>(column * 4 + row)] = matrix[column][row];
        }
    }
    record->geometry->set_matrix(values);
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
    if (override_row.base_color) {
        state.base_color = *override_row.base_color;
    }
    if (override_row.emissive) state.emissive = *override_row.emissive;
    if (override_row.specular_color) state.specular_color = *override_row.specular_color;
    if (override_row.metallic) state.metallic = *override_row.metallic;
    if (override_row.roughness) state.roughness = *override_row.roughness;
    if (override_row.ior) state.ior = *override_row.ior;
    if (override_row.specular_factor) state.specular_factor = *override_row.specular_factor;
    if (override_row.normal_scale) state.normal_scale = *override_row.normal_scale;
    if (override_row.occlusion_strength) state.occlusion_strength = *override_row.occlusion_strength;
    if (override_row.clearcoat) state.clearcoat = *override_row.clearcoat;
    if (override_row.clearcoat_roughness) state.clearcoat_roughness = *override_row.clearcoat_roughness;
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
    if (record == nullptr || !record->geometry) return Aabb{};
    const auto values = record->geometry->try_get_aabb();
    if (!values) return Aabb{};
    return Aabb{ktm::fvec3{(*values)[0], (*values)[1], (*values)[2]},
                ktm::fvec3{(*values)[3], (*values)[4], (*values)[5]}};
}

AssetState Actor::asset_state() const {
    if (!scene_) return AssetState::Failed;
    const auto* record = live_record(*scene_, id_);
    if (record == nullptr || !record->geometry) return AssetState::Failed;
    const auto status = record->geometry->get_render_status();
    if (status.failed) return AssetState::Failed;
    if (status.ready) return AssetState::Ready;
    if (status.observed) return AssetState::Loading;
    return AssetState::Queued;
}

}  // namespace Corona::Sdk
