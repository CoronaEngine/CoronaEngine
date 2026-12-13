#pragma once

#include <corona/sdk/scene.h>

#include <cstdint>

namespace Corona::Sdk {

/// One camera in a scene: a pose, a viewport rectangle, a projection and the vision/denoiser
/// selection. A camera describes where the eye is and how the frame is produced.
class Camera {
   public:
    Camera() = default;
    explicit operator bool() const;

    [[nodiscard]] CameraId id() const;

    [[nodiscard]] Pose pose() const;
    Status set_pose(const Pose& pose);

    [[nodiscard]] View view() const;
    Status set_view(const View& view);

    [[nodiscard]] Projection projection() const;
    Status set_projection(const Projection& projection);

    /// Vision/denoiser selection. Writes go through the camera state command queue and land on
    /// the optics tick; reads come from the published camera snapshot.
    Status set_vision(const VisionSettings& settings);
    /// Optional per-camera JSON overrides. An empty string keeps the previous override,
    /// and "{}" restores the renderer defaults for that family.
    Status set_vision(const VisionSettings& settings, const std::string& restir_settings,
                      const std::string& reblur_settings);
    [[nodiscard]] VisionSettings vision() const;

   private:
    friend class Scene;

    Camera(std::shared_ptr<Scene::Impl> scene, CameraId id);

    std::shared_ptr<Scene::Impl> scene_;
    CameraId id_{};
};

}  // namespace Corona::Sdk
