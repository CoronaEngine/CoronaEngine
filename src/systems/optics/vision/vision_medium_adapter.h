#pragma once

#include <cstddef>
#include <nlohmann/json_fwd.hpp>

namespace vision {
class Scene;
class ShapeInstance;
}

namespace Corona {
struct OpticsDevice;
}

namespace Corona::Systems::Vision {

struct VisionMediaTelemetry {
    std::size_t medium_count{};
    std::size_t boundary_count{};
    bool enabled{};
};

// Load medium definitions into a newly allocated logical scene after its private
// Geometry GPU resource is bound, before building surfaces with medium interfaces.
VisionMediaTelemetry configure_vision_media(::vision::Scene& scene,
    const nlohmann::json* media, bool enabled);

// Append material-free ordinary shapes after the surface builder clears/builds
// scene geometry. They share its mesh registry and acceleration structure.
std::size_t append_vision_medium_shapes(::vision::Scene& scene, const nlohmann::json* media);

// Undeclared surface interfaces inherit the incident medium. An explicit pair
// of null references is a transition to vacuum and must retain that distinction.
void attach_vision_medium_interface(::vision::Scene& scene,
    ::vision::ShapeInstance& instance, const OpticsDevice& optics);

}  // namespace Corona::Systems::Vision
