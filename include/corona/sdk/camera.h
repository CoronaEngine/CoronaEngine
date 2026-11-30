#pragma once

#include <corona/sdk/scene.h>

#include <cstdint>

namespace Corona::Sdk {

/// One camera in a scene: a pose, a viewport rectangle and a projection. Rendering settings are
/// not part of the SDK; a camera describes where the eye is, not how the frame is produced.
class Camera {
   public:
    Camera() = default;
    explicit operator bool() const noexcept;

    [[nodiscard]] CameraId id() const;

    [[nodiscard]] Pose pose() const;
    Status set_pose(const Pose& pose);

    [[nodiscard]] View view() const;
    Status set_view(const View& view);

    [[nodiscard]] Projection projection() const;
    Status set_projection(const Projection& projection);

   private:
    friend class Scene;

    Camera(std::shared_ptr<Scene::Impl> scene, CameraId id);

    std::shared_ptr<Scene::Impl> scene_;
    CameraId id_{};
};

}  // namespace Corona::Sdk
