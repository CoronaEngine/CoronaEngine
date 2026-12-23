#pragma once

#include <Horizon.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace Corona::Systems::OpticsDetail {

struct FollowCameraMesh {
    HardwareBuffer vertices, indices;
    uint32_t indexCount;

    // A missing LOD storage view can be filled from a different fallback LOD.
    // Only accept storage aliases of this exact (possibly skinned) draw pair.
    [[nodiscard]] bool matches(const HardwareBuffer& drawVertices, const HardwareBuffer& drawIndices,
                               uint32_t vertexCount, uint32_t maxIndex) const;
};

struct alignas(16) FollowCameraUniforms {
    std::array<float, 16> model, viewProjection;
    std::array<float, 4> tint;
    std::array<float, 2> extent;
    uint32_t textureIndex{}, textured{};
};
static_assert(sizeof(FollowCameraUniforms) == 160 &&
              offsetof(FollowCameraUniforms, model) == 0 && offsetof(FollowCameraUniforms, viewProjection) == 64 &&
              offsetof(FollowCameraUniforms, tint) == 128 && offsetof(FollowCameraUniforms, extent) == 144 &&
              offsetof(FollowCameraUniforms, textureIndex) == 152 && offsetof(FollowCameraUniforms, textured) == 156);

[[nodiscard]] RasterPipeline<> make_follow_camera_pipeline();
[[nodiscard]] HardwareExecutor::Command draw_follow_camera(
    const RasterPipeline<>& pipeline, const HardwareImage& color, const HardwareImage& depth,
    bool clear, const FollowCameraMesh& mesh, const FollowCameraUniforms& uniforms, const HardwareImage& texture);

}  // namespace Corona::Systems::OpticsDetail
