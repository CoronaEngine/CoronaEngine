#include <shared_data_hub.h>
#include <ecs/access.h>
#include <ecs/structural_commands.h>
#include <utils/scene_path_key.h>

#include <algorithm>
#include <utility>

namespace Corona {

ktm::fmat4x4 TransformSnapshotRow::compute_matrix() const {
    ktm::fquat qx = ktm::fquat::from_angle_x(euler_rotation.x);
    ktm::fquat qy = ktm::fquat::from_angle_y(euler_rotation.y);
    ktm::fquat qz = ktm::fquat::from_angle_z(euler_rotation.z);
    ktm::fquat rot_quat = qz * qy * qx;

    ktm::faffine3d affine;
    affine.translate(position).rotate(rot_quat).scale(scale);

    ktm::fmat4x4 result;
    affine >> result;
    return result * affine_basis;
}

ktm::fmat4x4 Ecs::Transform::compute_matrix() const {
    ktm::fquat qx = ktm::fquat::from_angle_x(euler_rotation.x);
    ktm::fquat qy = ktm::fquat::from_angle_y(euler_rotation.y);
    ktm::fquat qz = ktm::fquat::from_angle_z(euler_rotation.z);
    ktm::fquat rot_quat = qz * qy * qx;

    ktm::faffine3d affine;
    affine.translate(position).rotate(rot_quat).scale(scale);

    ktm::fmat4x4 result;
    affine >> result;
    return result * affine_basis;
}

SharedDataHub& SharedDataHub::instance() {
    if (auto* owned = Corona::RuntimeContext::find<SharedDataHub>()) return *owned;
    static SharedDataHub legacy;
    return legacy;
}

// Storage accessors definitions
//
// **拥有者线程专用原语**，且只是默认初始值的便捷入口：权威实现在
// `Ecs::create_*_entity()`（`src/ecs/structural_commands.h`），由 tick
// 边界的应用器调用。这些包装保留给单线程测试夹具与引擎装配期（还没有 DAG 线程）。
// 生产调用点一律走 `Ecs::request_create_*()` / `Ecs::request_destroy_entity()`。
ModelResource* find_model_resource(EntityId handle) {
    return Ecs::try_get<ModelResource>(handle);
}
ModelTransform* find_transform(EntityId handle) {
    return Ecs::try_get<ModelTransform>(handle);
}
GeometryDevice* find_geometry(EntityId handle) {
    return Ecs::try_get<GeometryDevice>(handle);
}
Ecs::ModelSource* find_model_source(EntityId handle) {
    return Ecs::try_get<Ecs::ModelSource>(handle);
}
MechanicsDevice* find_mechanics(EntityId handle) {
    return Ecs::try_get<MechanicsDevice>(handle);
}
Ecs::Bounds* find_bounds(EntityId handle) {
    return Ecs::try_get<Ecs::Bounds>(handle);
}
OpticsDevice* find_optics(EntityId handle) {
    return Ecs::try_get<OpticsDevice>(handle);
}
Ecs::Visibility* find_visibility(EntityId handle) {
    return Ecs::try_get<Ecs::Visibility>(handle);
}
ProfileDevice* find_profile(EntityId handle) {
    return Ecs::try_get<ProfileDevice>(handle);
}
ActorDevice* find_actor(EntityId handle) {
    return Ecs::try_get<ActorDevice>(handle);
}
void SharedDataHub::set_pinned(EntityId handle, bool pinned) {
    if (auto* streaming = Ecs::try_get<Ecs::StreamingPolicy>(handle)) {
        streaming->pinned = pinned;
    }
}
Ecs::StreamingPolicy* find_streaming(EntityId handle) {
    return Ecs::try_get<Ecs::StreamingPolicy>(handle);
}
Ecs::ModelPath* find_model_path(EntityId handle) {
    return Ecs::try_get<Ecs::ModelPath>(handle);
}
Ecs::Profiles* find_profiles(EntityId handle) {
    return Ecs::try_get<Ecs::Profiles>(handle);
}
Ecs::FollowCamera* find_follow_camera(EntityId handle) {
    return Ecs::try_get<Ecs::FollowCamera>(handle);
}

std::vector<std::uintptr_t> SharedDataHub::resolve_actor_geometry_handles(
    EntityId actor_handle) {
    std::vector<std::uintptr_t> geometry_handles;
    const auto append_geometry = [&geometry_handles](EntityId geometry_handle) {
        if (geometry_handle != 0 &&
            std::find(geometry_handles.begin(), geometry_handles.end(),
                      geometry_handle) == geometry_handles.end()) {
            geometry_handles.push_back(geometry_handle);
        }
    };

    const auto* actor = Ecs::try_get<ActorDevice>(actor_handle);
    if (!actor) {
        return geometry_handles;
    }
    const auto* actor_profiles = find_profiles(actor_handle);
    for (const auto profile_handle : actor_profiles != nullptr ? actor_profiles->handles
                                                              : std::vector<EntityId>{}) {
        const auto* profile = Ecs::try_get<ProfileDevice>(profile_handle);
        if (!profile) {
            continue;
        }
        append_geometry(profile->geometry_handle);
        if (const auto* mechanics = Ecs::try_get<MechanicsDevice>(profile->mechanics_handle)) {
            append_geometry(mechanics->geometry_handle);
        }
        if (const auto* optics = Ecs::try_get<OpticsDevice>(profile->optics_handle)) {
            append_geometry(optics->geometry_handle);
        }
        if (const auto* acoustics = Ecs::try_get<AcousticsDevice>(profile->acoustics_handle)) {
            append_geometry(acoustics->geometry_handle);
        }
    }
    return geometry_handles;
}

void SharedDataHub::SharedLeafState::set_actor_guid(EntityId actor_handle,
                                                    std::string actor_guid) {
    if (actor_handle == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(actor_metadata_mutex_);
    if (actor_guid.empty()) {
        actor_guids_.erase(actor_handle);
    } else {
        actor_guids_[actor_handle] = std::move(actor_guid);
    }
}

std::string SharedDataHub::SharedLeafState::actor_guid(EntityId actor_handle) const {
    std::lock_guard<std::mutex> lock(actor_metadata_mutex_);
    const auto it = actor_guids_.find(actor_handle);
    return it != actor_guids_.end() ? it->second : std::string{};
}






void SharedDataHub::SharedLeafState::clear_actor_metadata(EntityId actor_handle) {
    std::lock_guard<std::mutex> lock(actor_metadata_mutex_);
    actor_guids_.erase(actor_handle);
}

void SharedDataHub::set_actor_guid(EntityId actor_handle, std::string actor_guid) {
    leaf_state_.set_actor_guid(actor_handle, std::move(actor_guid));
}

std::string SharedDataHub::actor_guid(EntityId actor_handle) const {
    return leaf_state_.actor_guid(actor_handle);
}

void SharedDataHub::clear_actor_metadata(EntityId actor_handle) {
    leaf_state_.clear_actor_metadata(actor_handle);
}
CameraDevice* find_camera(EntityId handle) {
    return Ecs::try_get<CameraDevice>(handle);
}
SceneDevice* find_scene(EntityId handle) {
    return Ecs::try_get<SceneDevice>(handle);
}

void SharedDataHub::forget_image_lock(EntityId handle) {
    image_leases_.forget(handle);
}
std::shared_ptr<std::shared_mutex> SharedDataHub::ImageLeaseTable::lock_for(
    EntityId handle) const {
    std::lock_guard<std::mutex> guard(mutex_);
    auto& entry = locks_[handle];
    if (!entry) {
        entry = std::make_shared<std::shared_mutex>();
    }
    return entry;
}
void SharedDataHub::ImageLeaseTable::forget(EntityId handle) {
    std::lock_guard<std::mutex> guard(mutex_);
    locks_.erase(handle);
}
ImageAccess SharedDataHub::image_write(EntityId handle) {
    auto owner = image_leases_.lock_for(handle);
    std::unique_lock<std::shared_mutex> lock(*owner);
    return ImageAccess(std::move(lock), std::move(owner), handle, Ecs::try_get<ImageDevice>(handle));
}

namespace {

// CameraDevice -> 外部可读投影。只搬运"读者需要的字段"，内部状态（字符串设置、
// camera_handle 等）留在 DAG 内部。
CameraSnapshotRow make_camera_row(EntityId handle, const CameraDevice& camera) {
    CameraSnapshotRow row;
    row.handle = handle;
    row.position = camera.position;
    row.forward = camera.forward;
    row.world_up = camera.world_up;
    row.fov = camera.fov;
    row.aspect = camera.aspect;
    row.near_plane = camera.near_plane;
    row.far_plane = camera.far_plane;
    row.projection_x_sign = camera.projection_x_sign;
    row.width = camera.width;
    row.height = camera.height;
    row.surface = camera.surface;
    row.follows_default_surface = camera.follows_default_surface;
    row.view_open = camera.view_open;
    row.view_x = camera.view_x;
    row.view_y = camera.view_y;
    row.view_width = camera.view_width;
    row.view_height = camera.view_height;
    row.move_speed = camera.move_speed;
    row.vision_render_mode = camera.vision_render_mode;
    row.vision_denoise = camera.vision_denoise;
    row.vision_denoiser = camera.vision_denoiser;
    row.vision_accumulation = camera.vision_accumulation;
    row.vision_stable_planes = camera.vision_stable_planes;
    return row;
}

}  // namespace


void SharedDataHub::CameraSnapshotStore::publish() {
    CameraSnapshot snapshot;
    snapshot.tick = snapshot_.revision() + 1;
    auto cameras = Ecs::all_components<Corona::CameraDevice>();
    for (auto camera_it = cameras.begin(); camera_it != cameras.end(); ++camera_it) {
        const auto handle = camera_it.id();
        if (handle == 0) {
            continue;
        }
        snapshot.rows.push_back(make_camera_row(handle, *camera_it));
    }
    snapshot_.publish(std::move(snapshot));
}

void SharedDataHub::CameraSnapshotStore::seed(EntityId camera_handle,
                                              const CameraDevice& device) {
    if (camera_handle == 0) {
        return;
    }

    // The caller built this value itself (it is the create payload), so seeding never reads the
    // registry from a non-owner thread. It keeps the window between creation and the first
    // Optics tick from answering with defaults.
    const CameraSnapshotRow seeded = make_camera_row(camera_handle, device);

    CameraSnapshot next;
    if (auto current = snapshot_.read()) {
        next = *current;
    }
    auto it = std::find_if(next.rows.begin(), next.rows.end(),
                           [camera_handle](const CameraSnapshotRow& candidate) {
                               return candidate.handle == camera_handle;
                           });
    if (it == next.rows.end()) {
        next.rows.push_back(seeded);
    } else {
        *it = seeded;
    }
    snapshot_.publish(std::move(next));
}

void SharedDataHub::CameraSnapshotStore::remove(EntityId camera_handle) {
    if (camera_handle == 0) {
        return;
    }

    auto current = snapshot_.read();
    if (!current) {
        return;
    }
    CameraSnapshot next = *current;
    const auto before = next.rows.size();
    next.rows.erase(std::remove_if(next.rows.begin(), next.rows.end(),
                                   [camera_handle](const CameraSnapshotRow& row) {
                                       return row.handle == camera_handle;
                                   }),
                    next.rows.end());
    if (next.rows.size() != before) {
        snapshot_.publish(std::move(next));
    }
}

std::optional<CameraSnapshotRow> SharedDataHub::CameraSnapshotStore::row(
    EntityId camera_handle) const {
    if (camera_handle == 0) {
        return std::nullopt;
    }
    auto snapshot = snapshot_.read();
    if (!snapshot) {
        return std::nullopt;
    }
    for (const auto& row : snapshot->rows) {
        if (row.handle == camera_handle) {
            return row;
        }
    }
    return std::nullopt;
}

void SharedDataHub::publish_camera_snapshot() {
    camera_snapshots_.publish();
}

void SharedDataHub::seed_camera_snapshot(EntityId camera_handle, const CameraDevice& device) {
    camera_snapshots_.seed(camera_handle, device);
}

void SharedDataHub::remove_camera_snapshot_row(EntityId camera_handle) {
    camera_snapshots_.remove(camera_handle);
}

std::optional<CameraSnapshotRow> SharedDataHub::camera_row(EntityId camera_handle) const {
    return camera_snapshots_.row(camera_handle);
}

CameraSnapshotRow SharedDataHub::camera_view(EntityId camera_handle) const {
    CameraSnapshotRow view;
    view.handle = camera_handle;
    if (auto committed = camera_row(camera_handle)) {
        view = *committed;
    }

    // 叠加待处理的姿态命令（读己之写）
    if (const auto pending = camera_inbox_.peek_move(camera_handle)) {
        view.position = pending->position;
        view.forward = pending->forward;
        view.world_up = pending->world_up;
        view.fov = pending->fov;
    }

    // 叠加待处理的状态命令（按 fields 位掩码部分更新）
    if (const auto pending = camera_inbox_.peek_state_update(camera_handle)) {
        const auto& update = *pending;
        if (has_camera_state_field(update.fields, CameraStateUpdateField::Projection)) {
            view.projection_x_sign = update.projection_x_sign;
            view.near_plane = update.near_plane;
            view.far_plane = update.far_plane;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::Surface)) {
            view.surface = update.surface;
            view.follows_default_surface = false;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::Size)) {
            view.width = update.width;
            view.height = update.height;
            view.aspect = static_cast<float>(update.width) /
                          static_cast<float>(std::max(update.height, 1u));
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::VisionRenderMode)) {
            view.vision_render_mode = update.vision_render_mode;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::VisionDenoise)) {
            view.vision_denoise = update.vision_denoise;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::VisionDenoiser)) {
            view.vision_denoiser = update.vision_denoiser;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::VisionAccumulation)) {
            view.vision_accumulation = update.vision_accumulation;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::VisionStablePlanes)) {
            view.vision_stable_planes = update.vision_stable_planes;
        }
        if (has_camera_state_field(update.fields,
                                   CameraStateUpdateField::FollowsDefaultSurface)) {
            view.follows_default_surface = update.follows_default_surface;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::ViewState)) {
            view.view_open = update.view_open;
        }
        if (has_camera_state_field(update.fields, CameraStateUpdateField::ViewState) ||
            has_camera_state_field(update.fields, CameraStateUpdateField::ViewSettings)) {
            view.view_x = update.view_x;
            view.view_y = update.view_y;
            view.view_width = update.view_width;
            view.view_height = update.view_height;
            view.move_speed = update.move_speed;
        }
    }

    return view;
}

void SharedDataHub::TransformInbox::enqueue(TransformUpdateCommand command) {
    if (command.transform_handle == 0 || command.fields == TransformField::None) {
        return;
    }
    // LatestWins：同一个 transform 只保留最后一条，出队时按 CommandBuffer 内部
    // 单调序列排序，因此应用顺序与生产者线程的调度顺序无关。
    updates_.push(command);
}

std::vector<TransformUpdateCommand> SharedDataHub::TransformInbox::drain() {
    return updates_.drain();
}

void SharedDataHub::TransformInbox::erase(EntityId transform_handle) {
    updates_.erase(transform_handle);
}

std::optional<TransformUpdateCommand> SharedDataHub::TransformInbox::peek(
    EntityId transform_handle) const {
    return updates_.peek(transform_handle);
}

void SharedDataHub::enqueue_transform_update(TransformUpdateCommand command) {
    transform_inbox_.enqueue(command);
}

std::vector<TransformUpdateCommand> SharedDataHub::drain_transform_updates() {
    return transform_inbox_.drain();
}

void SharedDataHub::clear_transform_updates(EntityId transform_handle) {
    transform_inbox_.erase(transform_handle);
}

void SharedDataHub::TransformSnapshotStore::publish() {
    TransformSnapshot snapshot;
    snapshot.tick = snapshot_.revision() + 1;
    for (const auto entity : Ecs::view<ModelTransform>()) {
        const auto handle = Ecs::to_handle(entity);
        const auto& transform = Ecs::get<ModelTransform>(handle);
        if (handle == 0) {
            continue;
        }
        TransformSnapshotRow row;
        row.handle = handle;
        row.position = transform.position;
        row.euler_rotation = transform.euler_rotation;
        row.scale = transform.scale;
        row.affine_basis = transform.affine_basis;
        snapshot.rows.push_back(row);
    }
    snapshot_.publish(std::move(snapshot));
}

void SharedDataHub::publish_transform_snapshot() {
    transform_snapshots_.publish();
}

void SharedDataHub::GeometrySceneSnapshotStore::publish() {
    GeometrySceneSnapshot snapshot;
    snapshot.tick = snapshot_.revision() + 1;
    std::unordered_map<EntityId, CacheEntry> cache;
    auto geometry_components = Ecs::all_components<GeometryDevice>();
    for (auto geometry_it = geometry_components.cbegin(); geometry_it != geometry_components.cend();
         ++geometry_it) {
        const EntityId handle = geometry_it.id();
        if (handle == 0) {
            continue;
        }
        const auto& device = *geometry_it;
        auto row = geometry_scene_meta_row(device);
        row.handle = handle;
        // `model_id` is resolved here, on the owner thread, so external readers never have to
        // touch the registry to answer "which resource does this actor draw".
        if (row.model_resource_handle != 0) {
            if (const auto* resource = find_model_resource(row.model_resource_handle)) {
                row.model_id = resource->model_id;
            }
        }
        const auto previous = cache_.find(handle);
        if (previous != cache_.end()) {
            const auto& cached = previous->second;
            if (cached.nodes && cached.model_node_revision == row.model_node_revision &&
                cached.gpu_build_state == row.gpu_build_state &&
                cached.mesh_count == row.mesh_count &&
                cached.renderable_mesh_count == row.renderable_mesh_count) {
                row.nodes = cached.nodes;
            }
        }
        if (!row.nodes) {
            row.nodes = geometry_scene_nodes(device);
        }
        if (previous != cache_.end()) {
            const auto& cached = previous->second;
            if (cached.ik_chains && cached.ik_chains_revision == row.ik_chains_revision) {
                row.ik_chains = cached.ik_chains;
            }
        }
        if (!row.ik_chains) {
            row.ik_chains = geometry_scene_ik_chains(device);
        }
        cache[handle] = CacheEntry{row.model_node_revision, row.gpu_build_state,
                                   row.mesh_count, row.renderable_mesh_count,
                                   row.ik_chains_revision, row.nodes, row.ik_chains};
        snapshot.rows.push_back(std::move(row));
    }
    cache_ = std::move(cache);
    snapshot_.publish(std::move(snapshot));
}

void SharedDataHub::publish_geometry_scene_snapshot() {
    geometry_scene_snapshots_.publish();
}

std::optional<GeometrySceneRow> SharedDataHub::GeometrySceneSnapshotStore::row(
    EntityId geometry_handle) const {
    if (geometry_handle == 0) {
        return std::nullopt;
    }
    auto snapshot = snapshot_.read();
    if (!snapshot) {
        return std::nullopt;
    }
    for (const auto& row : snapshot->rows) {
        if (row.handle == geometry_handle) {
            return row;
        }
    }
    return std::nullopt;
}

std::optional<GeometrySceneRow> SharedDataHub::geometry_scene_row(
    EntityId geometry_handle) const {
    return geometry_scene_snapshots_.row(geometry_handle);
}


std::optional<TransformSnapshotRow> SharedDataHub::TransformSnapshotStore::row(
    EntityId transform_handle) const {
    if (transform_handle == 0) {
        return std::nullopt;
    }
    auto snapshot = snapshot_.read();
    if (!snapshot) {
        return std::nullopt;
    }
    for (const auto& row : snapshot->rows) {
        if (row.handle == transform_handle) {
            return row;
        }
    }
    return std::nullopt;
}

std::optional<TransformSnapshotRow> SharedDataHub::transform_row(
    EntityId transform_handle) const {
    return transform_snapshots_.row(transform_handle);
}

std::optional<TransformSnapshotRow> SharedDataHub::transform_view(
    EntityId transform_handle) const {
    if (transform_handle == 0) {
        return std::nullopt;
    }

    std::optional<TransformSnapshotRow> view = transform_row(transform_handle);
    if (auto pending = transform_inbox_.peek(transform_handle)) {
        if (!view.has_value()) {
            view.emplace();
            view->handle = transform_handle;
        }
        if (has_transform_field(pending->fields, TransformField::Position)) {
            view->position = pending->position;
        }
        if (has_transform_field(pending->fields, TransformField::Rotation)) {
            view->euler_rotation = pending->euler_rotation;
        }
        if (has_transform_field(pending->fields, TransformField::Scale)) {
            view->scale = pending->scale;
        }
        if (has_transform_field(pending->fields, TransformField::Matrix)) {
            // 与 set_matrix() 的应用语义一致：矩阵已含平移，TRS 被归一化。
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    view->affine_basis[c][r] = pending->matrix[c * 4 + r];
                }
            }
            view->affine_basis[3] = ktm::fvec4{0.0f, 0.0f, 0.0f, 1.0f};
            view->position = pending->position;
            view->euler_rotation = ktm::fvec3{0.0f, 0.0f, 0.0f};
            view->scale = ktm::fvec3{1.0f, 1.0f, 1.0f};
        }
    }
    return view;
}

void SharedDataHub::CameraInbox::enqueue_move(CameraMoveCommand command) {
    if (command.camera_handle == 0) {
        return;
    }
    // LatestWins：同一台相机只保留最后一条；出队顺序由 CommandBuffer 内部
    // 单调序列决定，与生产者线程的调度顺序无关。
    moves_.push(std::move(command));
}

std::vector<CameraMoveCommand> SharedDataHub::CameraInbox::drain_moves() {
    return moves_.drain();
}

std::optional<CameraMoveCommand> SharedDataHub::CameraInbox::peek_move(
    EntityId camera_handle) const {
    return moves_.peek(camera_handle);
}

void SharedDataHub::enqueue_camera_move(CameraMoveCommand command) {
    camera_inbox_.enqueue_move(std::move(command));
}

std::vector<CameraMoveCommand> SharedDataHub::drain_camera_moves() {
    return camera_inbox_.drain_moves();
}

void SharedDataHub::SharedLeafState::set_default_surface(void* surface, std::uint32_t width,
                                                         std::uint32_t height) {
    if (surface == nullptr || width == 0 || height == 0) return;
    std::lock_guard<std::mutex> guard(default_surface_mutex_);
    default_surface_ = DefaultSurfaceUpdate{surface, width, height};
    ++default_surface_version_;
}

std::uint64_t SharedDataHub::SharedLeafState::default_surface_version() const {
    std::lock_guard<std::mutex> guard(default_surface_mutex_);
    return default_surface_version_;
}

std::optional<DefaultSurfaceUpdate> SharedDataHub::SharedLeafState::default_surface() const {
    std::lock_guard<std::mutex> guard(default_surface_mutex_);
    if (default_surface_version_ == 0) return std::nullopt;
    return default_surface_;
}

void SharedDataHub::set_default_surface(void* surface, std::uint32_t width,
                                        std::uint32_t height) {
    leaf_state_.set_default_surface(surface, width, height);
}

std::uint64_t SharedDataHub::default_surface_version() const {
    return leaf_state_.default_surface_version();
}

std::optional<DefaultSurfaceUpdate> SharedDataHub::default_surface() const {
    return leaf_state_.default_surface();
}

void SharedDataHub::CameraInbox::enqueue_state_update(CameraStateUpdateCommand command) {
    if (command.camera_handle == 0 ||
        command.fields == CameraStateUpdateField::None) {
        return;
    }

    std::lock_guard<std::mutex> lock(state_update_mutex_);
    auto& pending = pending_state_updates_[command.camera_handle];
    if (pending.camera_handle == 0) {
        pending.camera_handle = command.camera_handle;
    }
    pending.sequence = ++state_update_sequence_;
    pending.fields = pending.fields | command.fields;

    if (has_camera_state_field(command.fields, CameraStateUpdateField::Projection)) {
        pending.projection_x_sign = command.projection_x_sign;
        pending.near_plane = command.near_plane;
        pending.far_plane = command.far_plane;
    }

    if (has_camera_state_field(command.fields, CameraStateUpdateField::Surface)) {
        pending.surface = command.surface;
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::Size)) {
        pending.width = command.width;
        pending.height = command.height;
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::Viewport)) {
        // 视口合并：窗口矩形、渲染目标尺寸、surface 归属与命令租约一起带走，
        // 否则 drain 出来的是默认值。
        pending.surface = command.surface;
        pending.view_open = command.view_open;
        pending.view_x = command.view_x;
        pending.view_y = command.view_y;
        pending.view_width = command.view_width;
        pending.view_height = command.view_height;
        pending.render_width = command.render_width;
        pending.render_height = command.render_height;
        pending.viewport_rect_active = command.viewport_rect_active;
        pending.authority = command.authority;
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionRenderMode)) {
        pending.vision_render_mode = command.vision_render_mode;
    }
    // 每台相机的请求值按 setting 存一份，drain 之后保留到渲染线程确认。
    auto remember = [&](CameraVisionSetting setting, auto&& fill) {
        auto& slot = requested_vision_[command.camera_handle]
                          [static_cast<std::size_t>(setting)];
        fill(slot);
        slot.sequence = pending.sequence;
    };
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionDenoise)) {
        pending.vision_denoise = command.vision_denoise;
        remember(CameraVisionSetting::Denoise,
                 [&](CameraVisionRequest& r) { r.enabled = command.vision_denoise; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionDenoiser)) {
        pending.vision_denoiser = command.vision_denoiser;
        remember(CameraVisionSetting::Denoiser,
                 [&](CameraVisionRequest& r) { r.denoiser = command.vision_denoiser; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionReblurSettings)) {
        pending.vision_reblur_settings = command.vision_reblur_settings;
        remember(CameraVisionSetting::ReblurSettings,
                 [&](CameraVisionRequest& r) { r.json = command.vision_reblur_settings; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionPtSettings)) {
        pending.vision_pt_settings = command.vision_pt_settings;
        remember(CameraVisionSetting::PtSettings,
                 [&](CameraVisionRequest& r) { r.json = command.vision_pt_settings; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionRestirSettings)) {
        pending.vision_restir_settings = command.vision_restir_settings;
        remember(CameraVisionSetting::RestirSettings,
                 [&](CameraVisionRequest& r) { r.json = command.vision_restir_settings; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionRelaxSettings)) {
        pending.vision_relax_settings = command.vision_relax_settings;
        remember(CameraVisionSetting::RelaxSettings,
                 [&](CameraVisionRequest& r) { r.json = command.vision_relax_settings; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionAccumulation)) {
        pending.vision_accumulation = command.vision_accumulation;
        remember(CameraVisionSetting::Accumulation,
                 [&](CameraVisionRequest& r) { r.enabled = command.vision_accumulation; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionStablePlanes)) {
        pending.vision_stable_planes = command.vision_stable_planes;
        remember(CameraVisionSetting::StablePlanes,
                 [&](CameraVisionRequest& r) { r.enabled = command.vision_stable_planes; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::ViewState)) {
        pending.view_open = command.view_open;
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::ViewState) ||
        has_camera_state_field(command.fields, CameraStateUpdateField::ViewSettings)) {
        pending.view_x = command.view_x;
        pending.view_y = command.view_y;
        pending.view_width = command.view_width;
        pending.view_height = command.view_height;
        pending.move_speed = command.move_speed;
    }
}

std::vector<CameraStateUpdateCommand> SharedDataHub::CameraInbox::drain_state_updates() {
    std::vector<CameraStateUpdateCommand> updates;
    {
        std::lock_guard<std::mutex> lock(state_update_mutex_);
        updates.reserve(pending_state_updates_.size());
        for (auto& [_, command] : pending_state_updates_) {
            updates.push_back(command);
        }
        pending_state_updates_.clear();
    }

    std::sort(updates.begin(), updates.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.sequence < rhs.sequence;
    });
    return updates;
}

std::optional<CameraStateUpdateCommand> SharedDataHub::CameraInbox::peek_state_update(
    EntityId camera_handle) const {
    std::lock_guard<std::mutex> lock(state_update_mutex_);
    auto it = pending_state_updates_.find(camera_handle);
    if (it == pending_state_updates_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<CameraVisionRequest> SharedDataHub::CameraInbox::requested_vision(
    EntityId camera_handle, CameraVisionSetting setting) const {
    std::lock_guard<std::mutex> lock(state_update_mutex_);
    const auto it = requested_vision_.find(camera_handle);
    if (it == requested_vision_.end()) return std::nullopt;
    const auto& slot = it->second[static_cast<std::size_t>(setting)];
    if (slot.sequence == 0) return std::nullopt;
    return slot;
}

void SharedDataHub::CameraInbox::acknowledge_vision(EntityId camera_handle,
                                                    CameraVisionSetting setting,
                                                    std::uint64_t applied_sequence) {
    std::lock_guard<std::mutex> lock(state_update_mutex_);
    const auto it = requested_vision_.find(camera_handle);
    if (it == requested_vision_.end()) return;
    auto& slot = it->second[static_cast<std::size_t>(setting)];
    if (slot.sequence != 0 && slot.sequence <= applied_sequence) {
        slot = CameraVisionRequest{};
    }
}

void SharedDataHub::CameraInbox::clear_state_updates(EntityId camera_handle) {
    std::lock_guard<std::mutex> lock(state_update_mutex_);
    pending_state_updates_.erase(camera_handle);
    requested_vision_.erase(camera_handle);
}

void SharedDataHub::CameraInbox::enqueue_release(CameraReleaseCommand command) {
    if (command.camera_handle == 0) {
        return;
    }

    clear_state_updates(command.camera_handle);
    // Fifo：同一相机多次释放不会被合并，顺序保持不变。
    releases_.push(command);
}

std::vector<CameraReleaseCommand> SharedDataHub::CameraInbox::drain_releases() {
    return releases_.drain();
}

void SharedDataHub::enqueue_camera_state_update(CameraStateUpdateCommand command) {
    camera_inbox_.enqueue_state_update(std::move(command));
}

std::vector<CameraStateUpdateCommand> SharedDataHub::drain_camera_state_updates() {
    return camera_inbox_.drain_state_updates();
}

std::optional<CameraVisionRequest> SharedDataHub::requested_camera_vision(
    EntityId camera_handle, CameraVisionSetting setting) const {
    return camera_inbox_.requested_vision(camera_handle, setting);
}

void SharedDataHub::acknowledge_camera_vision(EntityId camera_handle,
                                              CameraVisionSetting setting,
                                              std::uint64_t applied_sequence) {
    camera_inbox_.acknowledge_vision(camera_handle, setting, applied_sequence);
}

void SharedDataHub::clear_camera_state_updates(EntityId camera_handle) {
    camera_inbox_.clear_state_updates(camera_handle);
}

void SharedDataHub::enqueue_camera_release(CameraReleaseCommand command) {
    camera_inbox_.enqueue_release(command);
}

std::vector<CameraReleaseCommand> SharedDataHub::drain_camera_releases() {
    return camera_inbox_.drain_releases();
}



ViewportUiState SharedDataHub::SharedLeafState::viewport_ui_state(EntityId camera_handle) const {
    std::lock_guard<std::mutex> lock(viewport_ui_mutex_);
    const auto it = viewport_ui_states_.find(camera_handle);
    if (it != viewport_ui_states_.end()) {
        return it->second;
    }
    ViewportUiState state;
    state.camera_handle = camera_handle;
    return state;
}

ViewportUiState SharedDataHub::viewport_ui_state(EntityId camera_handle) const {
    return leaf_state_.viewport_ui_state(camera_handle);
}

}  // namespace Corona