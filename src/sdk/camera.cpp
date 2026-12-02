#include <corona/sdk/camera.h>

#include <corona/ecs/structural_commands.h>
#include <corona/shared_data_hub.h>
#include <corona/systems/geometry/scene_commands.h>

#include "scene_state.h"

#include <algorithm>
#include <cmath>

namespace Corona::Sdk {

namespace {

detail::CameraRecord* live_camera(detail::SceneState& state, CameraId id) {
    if (id.bits == 0) return nullptr;
    const auto index = static_cast<std::uint32_t>(id.bits & 0xffffffffu);
    const auto generation = static_cast<std::uint32_t>(id.bits >> 32);
    if (index == 0 || index > state.cameras.size()) return nullptr;
    auto& record = state.cameras[index - 1];
    if (!record || !record->alive) return nullptr;
    if (record->generation != generation) return nullptr;
    return record.get();
}

CameraId camera_id(std::size_t index, std::uint32_t generation) {
    return CameraId{make_handle(static_cast<std::uint32_t>(index), generation)};
}

Corona::CameraStateUpdateCommand view_command(std::uintptr_t handle, const View& view) {
    Corona::CameraStateUpdateCommand command{};
    command.camera_handle = handle;
    // ViewState also drives the window lifecycle; ViewSettings is the same rectangle without
    // touching it. The SDK's View always carries `open`, so it always takes the first branch.
    command.fields = Corona::CameraStateUpdateField::ViewState;
    command.view_open = view.open;
    command.view_x = 0;
    command.view_y = 0;
    command.view_width = std::max(view.width, 1);
    command.view_height = std::max(view.height, 1);
    command.move_speed = 1.0f;
    return command;
}

Corona::CameraStateUpdateCommand projection_command(std::uintptr_t handle,
                                                    const Projection& projection) {
    Corona::CameraStateUpdateCommand command{};
    command.camera_handle = handle;
    command.fields = Corona::CameraStateUpdateField::Projection;
    command.projection_x_sign = projection.mirrored ? -1.0f : 1.0f;
    command.near_plane = projection.near_plane;
    command.far_plane = projection.far_plane;
    return command;
}

}  // namespace

Result<Camera> Scene::create_camera(const CameraDesc& desc) {
    if (!impl_ || !impl_->alive || impl_->scene_handle == 0) return Status::ShuttingDown;

    auto record = std::make_unique<detail::CameraRecord>();

    Corona::Ecs::CreateCameraPayload payload{};
    const auto& pose = desc.pose;
    payload.camera.position = ktm::fvec3{pose.position.x, pose.position.y, pose.position.z};
    payload.camera.forward = ktm::fvec3{pose.forward.x, pose.forward.y, pose.forward.z};
    payload.camera.world_up = ktm::fvec3{pose.world_up.x, pose.world_up.y, pose.world_up.z};
    payload.camera.fov = pose.fov;
    payload.camera.width = static_cast<std::uint32_t>(std::max(desc.view.width, 1));
    payload.camera.height = static_cast<std::uint32_t>(std::max(desc.view.height, 1));
    payload.camera.aspect = static_cast<float>(std::max(desc.view.width, 1)) /
                            static_cast<float>(std::max(desc.view.height, 1));
    // The SDK has no surface concept: the host owns presentation.
    payload.camera.surface = nullptr;
    record->handle = Corona::Ecs::request_create_camera(std::move(payload));
    if (record->handle == 0) return Status::Internal;

    auto& hub = Corona::SharedDataHub::instance();
    // Seed the first frame so a read between creation and the next Optics tick is not defaults.
    hub.seed_camera_snapshot(record->handle);
    hub.enqueue_camera_state_update(view_command(record->handle, desc.view));

    record->projection = desc.projection;
    hub.enqueue_camera_state_update(projection_command(record->handle, desc.projection));
    record->alive = true;

    Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::AddCamera,
                               record->handle);

    const std::uint64_t index = impl_->cameras.size() + 1;
    const std::uint32_t generation = record->generation;
    impl_->cameras.push_back(std::move(record));
    ++impl_->revision;

    return Camera(impl_, camera_id(static_cast<std::size_t>(index), generation));
}

Status Scene::destroy_camera(Camera camera) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    if (!camera.scene_) return Status::NotFound;
    auto* record = live_camera(*impl_, camera.id_);
    if (record == nullptr) return Status::StaleHandle;

    Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::RemoveCamera,
                               record->handle);
    Corona::SharedDataHub::instance().enqueue_camera_release({.camera_handle = record->handle});
    record->alive = false;
    ++record->generation;
    ++impl_->revision;
    return Status::Ok;
}

Camera Scene::camera(CameraId id) const {
    if (!impl_ || !impl_->alive || live_camera(*impl_, id) == nullptr) return Camera{};
    return Camera(impl_, id);
}

std::size_t Scene::camera_count() const {
    if (!impl_ || !impl_->alive) return 0;
    std::size_t count = 0;
    for (const auto& record : impl_->cameras) {
        if (record && record->alive) ++count;
    }
    return count;
}

std::vector<Camera> Scene::cameras() const {
    std::vector<Camera> result;
    if (!impl_ || !impl_->alive) return result;
    result.reserve(impl_->cameras.size());
    for (std::size_t i = 0; i < impl_->cameras.size(); ++i) {
        const auto& record = impl_->cameras[i];
        if (record && record->alive) {
            const std::uint64_t index = static_cast<std::uint64_t>(i) + 1;
            Camera camera(impl_,
                          CameraId{make_handle(static_cast<std::uint32_t>(index), record->generation)});
            result.push_back(std::move(camera));
        }
    }
    return result;
}
// ============================================================================
// Camera
// ============================================================================

Camera::Camera(std::shared_ptr<Scene::Impl> scene, CameraId id)
    : scene_(std::move(scene)), id_(id) {}

Camera::operator bool() const noexcept {
    return scene_ != nullptr && live_camera(*scene_, id_) != nullptr;
}

CameraId Camera::id() const { return id_; }

Pose Camera::pose() const {
    if (!scene_) return Pose{};
    const auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Pose{};

    // Committed snapshot overlaid with pending commands: one view for every field.
    const auto view = Corona::SharedDataHub::instance().camera_view(record->handle);
    Pose result;
    result.position = ktm::fvec3{view.position.x, view.position.y, view.position.z};
    result.forward = ktm::fvec3{view.forward.x, view.forward.y, view.forward.z};
    result.world_up = ktm::fvec3{view.world_up.x, view.world_up.y, view.world_up.z};
    result.fov = view.fov;
    return result;
}

Status Camera::set_pose(const Pose& pose) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;

    Corona::CameraMoveCommand command{};
    command.camera_handle = record->handle;
    command.position = ktm::fvec3{pose.position.x, pose.position.y, pose.position.z};
    command.forward = ktm::fvec3{pose.forward.x, pose.forward.y, pose.forward.z};
    command.world_up = ktm::fvec3{pose.world_up.x, pose.world_up.y, pose.world_up.z};
    command.fov = pose.fov;
    Corona::SharedDataHub::instance().enqueue_camera_move(command);
    return Status::Ok;
}

View Camera::view() const {
    if (!scene_) return View{};
    const auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return View{};

    const auto view = Corona::SharedDataHub::instance().camera_view(record->handle);
    View result;
    result.open = view.view_open;
    result.width = static_cast<int>(view.view_width);
    result.height = static_cast<int>(view.view_height);
    return result;
}

Status Camera::set_view(const View& view) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;

    Corona::SharedDataHub::instance().enqueue_camera_state_update(
        view_command(record->handle, view));
    return Status::Ok;
}

Projection Camera::projection() const {
    if (!scene_) return Projection{};
    const auto* record = live_camera(*scene_, id_);
    return record == nullptr ? Projection{} : record->projection;
}

Status Camera::set_projection(const Projection& projection) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;
    if (!std::isfinite(projection.near_plane) || !std::isfinite(projection.far_plane) ||
        projection.near_plane <= 0.0f || projection.far_plane <= projection.near_plane) {
        return Status::InvalidArgument;
    }

    record->projection = projection;
    Corona::SharedDataHub::instance().enqueue_camera_state_update(
        projection_command(record->handle, projection));
    return Status::Ok;
}

}  // namespace Corona::Sdk
