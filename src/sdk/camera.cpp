#include <corona/sdk/camera.h>

#include "scene_state.h"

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

Corona::API::CameraViewState to_api_view(const View& view) {
    Corona::API::CameraViewState state;
    state.open = view.open;
    state.width = view.width;
    state.height = view.height;
    return state;
}

View from_api_view(const Corona::API::CameraViewState& state) {
    View view;
    view.open = state.open.value_or(false);
    view.width = state.width;
    view.height = state.height;
    return view;
}

}  // namespace

Result<Camera> Scene::create_camera(const CameraDesc& desc) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;

    auto record = std::make_unique<detail::CameraRecord>();
    record->camera = std::make_unique<Corona::API::Camera>();
    if (!record->camera->is_valid()) return Status::Internal;

    const auto& pose = desc.pose;
    record->camera->set({pose.position.x, pose.position.y, pose.position.z},
                        {pose.forward.x, pose.forward.y, pose.forward.z},
                        {pose.world_up.x, pose.world_up.y, pose.world_up.z}, pose.fov);
    record->camera->set_view(to_api_view(desc.view));
    record->camera->set_projection(desc.projection.mirrored ? -1.0f : 1.0f,
                                   desc.projection.near_plane, desc.projection.far_plane);
    record->alive = true;

    impl_->scene->add_camera(record->camera.get());
    impl_->cameras.push_back(std::move(record));
    ++impl_->revision;

    const std::uint64_t index = impl_->cameras.size();
    return Camera(impl_, camera_id(index, impl_->cameras.back()->generation));
}

Status Scene::destroy_camera(Camera camera) {
    if (!impl_ || !impl_->alive || !camera.scene_) return Status::ShuttingDown;
    auto* record = live_camera(*impl_, camera.id_);
    if (record == nullptr) return Status::StaleHandle;

    impl_->scene->remove_camera(record->camera.get());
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
    if (record == nullptr || !record->camera) return Pose{};

    const auto pose = record->camera->get_pose();
    Pose result;
    result.position = ktm::fvec3{pose.position[0], pose.position[1], pose.position[2]};
    result.forward = ktm::fvec3{pose.forward[0], pose.forward[1], pose.forward[2]};
    result.world_up = ktm::fvec3{pose.world_up[0], pose.world_up[1], pose.world_up[2]};
    result.fov = pose.fov;
    return result;
}

Status Camera::set_pose(const Pose& pose) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || !record->camera) return Status::StaleHandle;
    record->camera->set({pose.position.x, pose.position.y, pose.position.z},
                        {pose.forward.x, pose.forward.y, pose.forward.z},
                        {pose.world_up.x, pose.world_up.y, pose.world_up.z}, pose.fov);
    return Status::Ok;
}

View Camera::view() const {
    if (!scene_) return View{};
    const auto* record = live_camera(*scene_, id_);
    if (record == nullptr || !record->camera) return View{};
    return from_api_view(record->camera->get_view());
}

Status Camera::set_view(const View& view) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || !record->camera) return Status::StaleHandle;
    record->camera->set_view(to_api_view(view));
    return Status::Ok;
}

Projection Camera::projection() const {
    if (!scene_) return Projection{};
    const auto* record = live_camera(*scene_, id_);
    if (record == nullptr || !record->camera) return Projection{};

    const auto values = record->camera->get_projection();
    Projection result;
    result.mirrored = values[0] < 0.0f;
    result.near_plane = values[1];
    result.far_plane = values[2];
    return result;
}

Status Camera::set_projection(const Projection& projection) {
    if (!scene_) return Status::ShuttingDown;
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || !record->camera) return Status::StaleHandle;
    record->camera->set_projection(projection.mirrored ? -1.0f : 1.0f, projection.near_plane,
                                   projection.far_plane);
    return Status::Ok;
}

}  // namespace Corona::Sdk
