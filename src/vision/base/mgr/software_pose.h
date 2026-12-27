#pragma once

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace vision {
class Mesh;

namespace sdf {

// Internal to the synchronous Mechanics -> Vision geometry publication.
// GPU writers outside this scope can modify the same vertex buffer without
// updating the motion-history palette. Never infer a pose from that palette.
using Matrices = std::vector<std::array<float, 16>>;
struct CompletedPose {
    const Mesh *mesh;
    std::shared_ptr<const Matrices> matrices;
    std::array<float, 3> lower, upper;
};

class PoseScope {
    std::span<const CompletedPose> previous_;
public:
    explicit PoseScope(std::span<const CompletedPose> poses) noexcept;
    ~PoseScope();
    PoseScope(const PoseScope &) = delete;
    PoseScope &operator=(const PoseScope &) = delete;
};

}// namespace sdf
}// namespace vision
