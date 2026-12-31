#include <concurrency/dispatch.h>
#include <core/shared_data_hub.h>
#include <kernel/state.h>
#include <ecs/access.h>
#include <ecs/structural_commands.h>
#include <systems/geometry/transform_commands.h>
#include <utils/scene_path_key.h>

#include <algorithm>
#include <utility>

namespace Corona {

namespace {

TransformSnapshotRow snapshot_pose(EntityId handle, const ModelTransform& pose) {
    return {handle, pose.position, pose.euler_rotation, pose.scale, pose.affine_basis};
}

template <typename Pose>
ktm::fmat4x4 compose_pose(const Pose& pose) {
    ktm::fquat qx = ktm::fquat::from_angle_x(pose.euler_rotation.x);
    ktm::fquat qy = ktm::fquat::from_angle_y(pose.euler_rotation.y);
    ktm::fquat qz = ktm::fquat::from_angle_z(pose.euler_rotation.z);
    ktm::fquat rot_quat = qz * qy * qx;

    ktm::faffine3d affine;
    affine.translate(pose.position).rotate(rot_quat).scale(pose.scale);

    ktm::fmat4x4 result;
    affine >> result;
    return result * pose.affine_basis;
}

}  // namespace

ktm::fmat4x4 TransformSnapshotRow::compute_matrix() const {
    return compose_pose(*this);
}

ktm::fmat4x4 Ecs::Transform::compute_matrix() const {
    return compose_pose(*this);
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

void SharedDataHub::set_actor_guid(EntityId actor_handle, std::string actor_guid) {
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

std::string SharedDataHub::actor_guid(EntityId actor_handle) const {
    std::lock_guard<std::mutex> lock(actor_metadata_mutex_);
    const auto it = actor_guids_.find(actor_handle);
    return it != actor_guids_.end() ? it->second : std::string{};
}






void SharedDataHub::clear_actor_metadata(EntityId actor_handle) {
    std::lock_guard<std::mutex> lock(actor_metadata_mutex_);
    actor_guids_.erase(actor_handle);
}
CameraDevice* find_camera(EntityId handle) {
    return Ecs::try_get<CameraDevice>(handle);
}
SceneDevice* find_scene(EntityId handle) {
    return Ecs::try_get<SceneDevice>(handle);
}

void SharedDataHub::forget_image_lock(EntityId handle) {
    std::lock_guard<std::mutex> guard(image_locks_mutex_);
    image_locks_.erase(handle);
}
std::shared_ptr<std::shared_mutex> SharedDataHub::image_lock_for(EntityId handle) const {
    std::lock_guard<std::mutex> guard(image_locks_mutex_);
    auto& entry = image_locks_[handle];
    if (!entry) {
        entry = std::make_shared<std::shared_mutex>();
    }
    return entry;
}
ImageAccess SharedDataHub::image_write(EntityId handle) {
    auto owner = image_lock_for(handle);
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
    row.window = camera.window;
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
    row.vision_super_resolution = camera.vision_super_resolution;
    row.vision_frame_generation = camera.vision_frame_generation;
    row.vision_frame = camera.vision_frame;
    return row;
}

}  // namespace


SharedDataHub::CameraProgress SharedDataHub::camera_progress() const {
    std::lock_guard lock(camera_state_update_mutex_);
    return camera_progress_;
}

void SharedDataHub::publish_camera_snapshot() {
    {
        std::lock_guard lock(camera_state_update_mutex_);
        camera_progress_.moves.finish_apply();
        camera_progress_.settings.finish_apply();
    }
    CameraSnapshot snapshot;
    auto cameras = Ecs::all_components<Corona::CameraDevice>();
    for (auto camera_it = cameras.begin(); camera_it != cameras.end(); ++camera_it) {
        const auto handle = camera_it.id();
        if (handle == 0) {
            continue;
        }
        snapshot.rows.push_back(make_camera_row(handle, *camera_it));
    }
    std::lock_guard lock(camera_state_update_mutex_);
    snapshot.tick = camera_snapshot_.revision() + 1;
    camera_snapshot_.publish(std::move(snapshot));
    camera_progress_.moves.publish();
    camera_progress_.settings.publish();
    applying_cameras_.clear();
}


void SharedDataHub::seed_camera_snapshot(EntityId camera_handle, const CameraDevice& device) {
    if (camera_handle == 0) {
        return;
    }

    // The caller built this value itself (it is the create payload), so seeding never reads the
    // registry from a non-owner thread. It keeps the window between creation and the first
    // Optics tick from answering with defaults.
    const CameraSnapshotRow seeded = make_camera_row(camera_handle, device);

    std::lock_guard lock(camera_state_update_mutex_);
    CameraSnapshot next;
    if (auto current = camera_snapshot_.read()) {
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
    camera_snapshot_.publish(std::move(next));
}

void SharedDataHub::remove_camera_snapshot_row(EntityId camera_handle) {
    if (camera_handle == 0) {
        return;
    }

    std::lock_guard lock(camera_state_update_mutex_);
    clear_camera_updates_locked(camera_handle);
    auto current = camera_snapshot_.read();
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
        camera_snapshot_.publish(std::move(next));
    }
}

std::optional<CameraSnapshotRow> SharedDataHub::camera_row(EntityId camera_handle) const {
    using Batch = Kernel::State::StateBatch<CameraSnapshot, CameraPatch>;
    if (const auto* batch = Kernel::State::ReadScope::find<Batch>(&camera_snapshot_))
        return batch->lookup(camera_handle);
    return Kernel::State::StateQuery<CameraSnapshot>::lookup(camera_snapshot_.read(), camera_handle);
}

namespace {

template <typename Move>
void project_camera_move(CameraSnapshotRow& view, const Move& move) {
    view.position = move.position;
    view.forward = move.forward;
    view.world_up = move.world_up;
    view.fov = move.fov;
}

template <typename Update>
void project_camera_state(CameraSnapshotRow& view, const Update& update) {
    if (has_camera_state_field(update.fields, CameraStateUpdateField::Projection)) {
        view.projection_x_sign = update.projection_x_sign;
        view.near_plane = update.near_plane;
        view.far_plane = update.far_plane;
    }
    if (has_camera_state_field(update.fields, CameraStateUpdateField::Surface)) {
        view.window = update.window;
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
    if (has_camera_state_field(update.fields, CameraStateUpdateField::VisionSuperResolution)) {
        view.vision_super_resolution = update.vision_super_resolution;
    }
    if (has_camera_state_field(update.fields, CameraStateUpdateField::VisionFrameGeneration)) {
        view.vision_frame_generation = update.vision_frame_generation;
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

}  // namespace

void SharedDataHub::CameraPatch::include(const CameraMoveCommand& move) {
    project_camera_move(*this, move);
    moved = true;
}

void SharedDataHub::CameraPatch::include(const CameraStateUpdateCommand& state) {
    project_camera_state(*this, state);
    fields = fields | state.fields;
}

void SharedDataHub::CameraPatch::project(CameraSnapshotRow& row, const CameraPatch& patch) {
    if (patch.moved) project_camera_move(row, patch);
    project_camera_state(row, patch);
}

CameraSnapshotRow SharedDataHub::camera_view(EntityId camera_handle) const {
    using Batch = Kernel::State::StateBatch<CameraSnapshot, CameraPatch>;
    if (const auto* batch = Kernel::State::ReadScope::find<Batch>(&camera_snapshot_)) {
        return batch->view(camera_handle, {}, CameraPatch::project)
            .value_or(CameraSnapshotRow{.handle = camera_handle});
    }
    Kernel::State::StateQuery<CameraSnapshot> query;
    std::optional<CameraPatch> applying;
    std::optional<CameraPatch> pending;
    {
        std::lock_guard lock(camera_state_update_mutex_);
        query.snapshot = camera_snapshot_.read();
        if (const auto it = applying_cameras_.find(camera_handle); it != applying_cameras_.end()) {
            applying = it->second;
        }
        if (auto move = camera_moves_.peek(camera_handle)) pending.emplace().include(*move);
        if (auto it = pending_camera_state_updates_.find(camera_handle);
            it != pending_camera_state_updates_.end()) {
            if (!pending) pending.emplace();
            pending->include(it->second);
        }
    }
    auto view = std::move(query).resolve(camera_handle, {}, CameraPatch::project, applying, pending);
    return view.value_or(CameraSnapshotRow{.handle = camera_handle});
}

void SharedDataHub::seed_transform_preview(EntityId handle, const ModelTransform& pose) {
    std::lock_guard lock(transform_update_mutex_);
    transform_previews_[handle] = snapshot_pose(handle, pose);
    transform_progress_.submit();
}

void SharedDataHub::enqueue_transform_update(TransformUpdateCommand command) {
    if (command.transform_handle == 0 || command.fields == TransformField::None) {
        return;
    }
    // LatestWins：同一个 transform 只保留最后一条，出队时按 CommandBuffer 内部
    // 单调序列排序，因此应用顺序与生产者线程的调度顺序无关。
    std::lock_guard lock(transform_update_mutex_);
    transform_updates_.push(std::move(command));
    transform_progress_.submit();
}

std::size_t SharedDataHub::apply_pending_transform_updates() {
    std::lock_guard lock(transform_update_mutex_);
    const auto commands = transform_updates_.drain();
    transform_progress_.begin_apply();
    std::size_t applied = 0;
    for (const auto& command : commands) {
        if (const auto* pose = apply_transform_update(command)) {
            const auto handle = command.transform_handle;
            transform_previews_[handle] = snapshot_pose(handle, *pose);
            ++applied;
        }
    }
    // A cancelled or destroyed handle also settles its place in the batch.
    transform_progress_.finish_apply();
    return applied;
}

Dispatch::ExecutionProgress SharedDataHub::transform_progress() const {
    std::lock_guard lock(transform_update_mutex_);
    return transform_progress_;
}

void SharedDataHub::clear_transform_updates(EntityId transform_handle) {
    std::lock_guard lock(transform_update_mutex_);
    transform_updates_.erase(transform_handle);
    transform_previews_.erase(transform_handle);
}

void SharedDataHub::publish_transform_snapshot() {
    TransformSnapshot snapshot;
    snapshot.tick = transform_snapshot_.revision() + 1;
    const auto poses = Ecs::view<ModelTransform>();
    snapshot.rows.reserve(poses.size());
    for (const auto entity : poses) {
        const auto handle = Ecs::to_handle(entity);
        if (handle == 0) continue;
        snapshot.rows.push_back(snapshot_pose(handle, Ecs::get<ModelTransform>(handle)));
    }
    std::lock_guard lock(transform_update_mutex_);
    transform_snapshot_.publish(std::move(snapshot));
    transform_progress_.publish();
    transform_previews_.clear();
}

void SharedDataHub::publish_geometry_scene_snapshot() {
    const auto previous = geometry_scene_snapshot_.read();
    GeometrySceneSnapshot snapshot;
    std::size_t index = 0;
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
        // The immutable publication is also the cache. A different entity at
        // the same dense index must never inherit the old entity's lists.
        const auto* cached = previous && index < previous->rows.size()
                                 ? &previous->rows[index] : nullptr;
        if (cached && cached->handle == handle &&
            cached->model_resource_handle == row.model_resource_handle && cached->model_id == row.model_id) {
            if (cached->model_node_revision == row.model_node_revision &&
                cached->gpu_build_state == row.gpu_build_state &&
                cached->mesh_count == row.mesh_count &&
                cached->renderable_mesh_count == row.renderable_mesh_count &&
                cached->model_node_total == row.model_node_total) {
                row.nodes = cached->nodes;
            }
            if (cached->ik_chains_revision == row.ik_chains_revision) {
                row.ik_chains = cached->ik_chains;
            }
        }
        if (!row.nodes) row.nodes = geometry_scene_nodes(device);
        if (!row.ik_chains) row.ik_chains = geometry_scene_ik_chains(device);
        // Defer allocation and copying the unchanged prefix until the first change.
        if (snapshot.rows.empty() && cached && row == *cached) {
            ++index;
            continue;
        }
        if (snapshot.rows.empty() && previous) {
            snapshot.rows.reserve(previous->rows.size());
            snapshot.rows.assign(previous->rows.begin(), previous->rows.begin() + index);
        }
        snapshot.rows.push_back(std::move(row));
        ++index;
    }
    if (snapshot.rows.empty() && previous) {
        if (index == previous->rows.size()) return;
        // Removal of a suffix, including the last entity in the scene.
        snapshot.rows.assign(previous->rows.begin(), previous->rows.begin() + index);
    }
    snapshot.tick = previous ? previous->tick + 1 : 1;
    geometry_scene_snapshot_.publish(std::move(snapshot));
}


std::optional<GeometrySceneRow> SharedDataHub::geometry_scene_row(EntityId geometry_handle) const {
    if (geometry_handle == 0) {
        return std::nullopt;
    }
    using Rows = Kernel::State::PublishedRows<GeometrySceneSnapshot>;
    if (const auto* rows = Kernel::State::ReadScope::find<Rows>(&geometry_scene_snapshot_))
        return rows->lookup(geometry_handle);
    return Kernel::State::StateQuery<GeometrySceneSnapshot>::lookup(geometry_scene_snapshot_.read(), geometry_handle);
}


std::optional<TransformSnapshotRow> SharedDataHub::transform_row(
    EntityId transform_handle) const {
    using Batch = Kernel::State::StateBatch<TransformSnapshot, TransformUpdateCommand>;
    if (const auto* batch = Kernel::State::ReadScope::find<Batch>(&transform_snapshot_))
        return batch->lookup(transform_handle);
    return Kernel::State::StateQuery<TransformSnapshot>::lookup(transform_snapshot_.read(), transform_handle);
}

std::optional<TransformSnapshotRow> SharedDataHub::transform_view(
    EntityId transform_handle) const {
    if (transform_handle == 0) {
        return std::nullopt;
    }

    using Batch = Kernel::State::StateBatch<TransformSnapshot, TransformUpdateCommand>;
    if (const auto* batch = Kernel::State::ReadScope::find<Batch>(&transform_snapshot_))
        return batch->view(transform_handle, {}, apply_transform_fields<TransformSnapshotRow>);
    Kernel::State::StateQuery<TransformSnapshot> query;
    std::optional<TransformUpdateCommand> pending;
    {
        std::lock_guard lock(transform_update_mutex_);
        const auto it = transform_previews_.find(transform_handle);
        if (it != transform_previews_.end()) query.preview = it->second;
        else query.snapshot = transform_snapshot_.read();
        pending = transform_updates_.peek(transform_handle);
    }
    return std::move(query).resolve(transform_handle, {}, apply_transform_fields<TransformSnapshotRow>,
                                    pending);
}

void SharedDataHub::pin_scene_state(Kernel::State::ReadScope& scope) const {
    std::scoped_lock lock(transform_update_mutex_, camera_state_update_mutex_);
    scope.pin(&transform_snapshot_, [&] {
        Kernel::State::StateBatch<TransformSnapshot, TransformUpdateCommand> batch(transform_snapshot_.read());
        batch.previews = transform_previews_;
        batch.pending = transform_updates_.copy_latest();
        return batch;
    });
    scope.pin(&camera_snapshot_, [&] {
        Kernel::State::StateBatch<CameraSnapshot, CameraPatch> batch(camera_snapshot_.read());
        batch.applying = applying_cameras_;
        for (const auto& [handle, move] : camera_moves_.copy_latest()) batch.pending[handle].include(move);
        for (const auto& [handle, state] : pending_camera_state_updates_) batch.pending[handle].include(state);
        return batch;
    });
    scope.pin(&geometry_scene_snapshot_, [&] {
        return Kernel::State::PublishedRows<GeometrySceneSnapshot>(geometry_scene_snapshot_.read());
    });
}

void SharedDataHub::enqueue_camera_move(CameraMoveCommand command) {
    if (command.camera_handle == 0) {
        return;
    }
    // LatestWins：同一台相机只保留最后一条；出队顺序由 CommandBuffer 内部
    // 单调序列决定，与生产者线程的调度顺序无关。
    std::lock_guard lock(camera_state_update_mutex_);
    camera_moves_.push(std::move(command));
    camera_progress_.moves.submit();
}

std::vector<CameraMoveCommand> SharedDataHub::drain_camera_moves() {
    std::lock_guard lock(camera_state_update_mutex_);
    auto moves = camera_moves_.drain();
    camera_progress_.moves.begin_apply();
    for (const auto& move : moves) applying_cameras_[move.camera_handle].include(move);
    return moves;
}

void SharedDataHub::set_default_surface(WindowKey window, std::uint32_t width, std::uint32_t height) {
    if (!window || width == 0 || height == 0) return;
    std::lock_guard<std::mutex> guard(default_surface_mutex_);
    default_surface_ = DefaultSurfaceUpdate{window, width, height};
    ++default_surface_version_;
}

void SharedDataHub::clear_default_surface(WindowKey expected) {
    std::lock_guard<std::mutex> guard(default_surface_mutex_);
    if (!expected || default_surface_.window != expected) return;
    default_surface_ = {};
    ++default_surface_version_;
}

std::uint64_t SharedDataHub::default_surface_version() const {
    std::lock_guard<std::mutex> guard(default_surface_mutex_);
    return default_surface_version_;
}

std::optional<DefaultSurfaceUpdate> SharedDataHub::default_surface() const {
    std::lock_guard<std::mutex> guard(default_surface_mutex_);
    if (!default_surface_.window) return std::nullopt;
    return default_surface_;
}

void SharedDataHub::enqueue_camera_state_update(CameraStateUpdateCommand command) {
    if (command.camera_handle == 0 ||
        command.fields == CameraStateUpdateField::None) {
        return;
    }

    std::lock_guard<std::mutex> lock(camera_state_update_mutex_);
    auto& pending = pending_camera_state_updates_[command.camera_handle];
    if (pending.camera_handle == 0) {
        pending.camera_handle = command.camera_handle;
    }
    pending.sequence = camera_progress_.settings.submit();
    pending.fields = pending.fields | command.fields;

    if (has_camera_state_field(command.fields, CameraStateUpdateField::Projection)) {
        pending.projection_x_sign = command.projection_x_sign;
        pending.near_plane = command.near_plane;
        pending.far_plane = command.far_plane;
    }

    if (has_camera_state_field(command.fields, CameraStateUpdateField::Surface)) {
        pending.window = command.window;
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::Size)) {
        pending.width = command.width;
        pending.height = command.height;
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::Viewport)) {
        // 视口合并：窗口矩形、渲染目标尺寸、surface 归属与命令租约一起带走，
        // 否则 drain 出来的是默认值。
        pending.window = command.window;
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
        auto& slot = requested_camera_vision_[command.camera_handle]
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
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionSuperResolution)) {
        pending.vision_super_resolution = command.vision_super_resolution;
        remember(CameraVisionSetting::SuperResolution,
                 [&](CameraVisionRequest& r) { r.enabled = command.vision_super_resolution; });
    }
    if (has_camera_state_field(command.fields, CameraStateUpdateField::VisionFrameGeneration)) {
        pending.vision_frame_generation = command.vision_frame_generation;
        remember(CameraVisionSetting::FrameGeneration,
                 [&](CameraVisionRequest& r) { r.enabled = command.vision_frame_generation; });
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

std::vector<CameraStateUpdateCommand> SharedDataHub::drain_camera_state_updates() {
    std::vector<CameraStateUpdateCommand> updates;
    {
        std::lock_guard<std::mutex> lock(camera_state_update_mutex_);
        updates.reserve(pending_camera_state_updates_.size());
        for (auto& [_, command] : pending_camera_state_updates_) {
            // Renderer preferences have a distinct requested/acknowledged contract.
            // Once drained, only requested_camera_vision() exposes uncommitted values.
            using Field = CameraStateUpdateField;
            constexpr auto preview = Field::Projection | Field::Surface | Field::Size |
                                     Field::FollowsDefaultSurface | Field::ViewState |
                                     Field::ViewSettings | Field::VisionRenderMode;
            if (has_camera_state_field(command.fields, preview)) {
                auto& patch = applying_cameras_[command.camera_handle];
                patch.include(command);
                patch.fields = static_cast<Field>(static_cast<std::uint32_t>(patch.fields) &
                                                  static_cast<std::uint32_t>(preview));
            }
            updates.push_back(std::move(command));
        }
        pending_camera_state_updates_.clear();
        camera_progress_.settings.begin_apply();
    }

    std::sort(updates.begin(), updates.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.sequence < rhs.sequence;
    });
    return updates;
}

std::optional<CameraVisionRequest> SharedDataHub::requested_camera_vision(
    EntityId camera_handle, CameraVisionSetting setting) const {
    std::lock_guard<std::mutex> lock(camera_state_update_mutex_);
    const auto it = requested_camera_vision_.find(camera_handle);
    if (it == requested_camera_vision_.end()) return std::nullopt;
    const auto& slot = it->second[static_cast<std::size_t>(setting)];
    if (slot.sequence == 0) return std::nullopt;
    return slot;
}

void SharedDataHub::acknowledge_camera_vision(EntityId camera_handle,
                                              CameraVisionSetting setting,
                                              std::uint64_t applied_sequence) {
    std::lock_guard<std::mutex> lock(camera_state_update_mutex_);
    const auto it = requested_camera_vision_.find(camera_handle);
    if (it == requested_camera_vision_.end()) return;
    auto& slot = it->second[static_cast<std::size_t>(setting)];
    if (slot.sequence != 0 && slot.sequence <= applied_sequence) {
        slot = CameraVisionRequest{};
    }
}

void SharedDataHub::clear_camera_state_updates(EntityId camera_handle) {
    std::lock_guard<std::mutex> lock(camera_state_update_mutex_);
    clear_camera_updates_locked(camera_handle);
}

void SharedDataHub::clear_camera_updates_locked(EntityId camera_handle) {
    applying_cameras_.erase(camera_handle);
    camera_moves_.erase(camera_handle);
    pending_camera_state_updates_.erase(camera_handle);
    requested_camera_vision_.erase(camera_handle);
}

void SharedDataHub::enqueue_camera_release(CameraReleaseCommand command) {
    if (command.camera_handle == 0) {
        return;
    }

    clear_camera_state_updates(command.camera_handle);
    // Fifo：同一相机多次释放不会被合并，顺序保持不变。
    (void)Dispatch::post(camera_releases_, command);
}

std::vector<CameraReleaseCommand> SharedDataHub::drain_camera_releases() {
    return camera_releases_.drain();
}

}  // namespace Corona
