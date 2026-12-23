#include "follow_camera.h"

#include "../common/shader_layouts.h"
#include "dsl/api/shader.h"
#include OCARINA_SHADER(shaders/follow_camera_vert.slang)
#include OCARINA_SHADER(shaders/follow_camera_frag.slang)

#include <utility>

namespace Corona::Systems::OpticsDetail {
namespace {

using Raster = ::RasterPipeline<>;

struct GeometryPush {
    uint32_t vertices{}, indices{}, strideWords, indexBytes;
};
static_assert(sizeof(GeometryPush) == 16 && offsetof(GeometryPush, vertices) == 0 &&
              offsetof(GeometryPush, indices) == 4 && offsetof(GeometryPush, strideWords) == 8 &&
              offsetof(GeometryPush, indexBytes) == 12);
static_assert(sizeof(Raster::IndirectPacket) == 16);

}  // namespace

bool FollowCameraMesh::matches(const HardwareBuffer& drawVertices, const HardwareBuffer& drawIndices,
                               uint32_t vertexCount, uint32_t maxIndex) const {
    if (!vertices || !indices || vertices != drawVertices || indices != drawIndices ||
        !indexCount || indexCount % 3 != 0 || maxIndex >= vertexCount ||
        vertices.getElementCount() != vertexCount) {
        return false;
    }
    const auto stride = vertices.getElementSize();
    const auto bytes = indices.getElementSize();
    if (stride < 32 || stride % 4 != 0 || (bytes != 2 && bytes != 4)) return false;
    // The last packed uint16 pair must fit in the descriptor even for a single triangle.
    const auto padded = uint64_t(indexCount) + (bytes == 2 ? indexCount % 2 : 0);
    return indices.getElementCount() == padded;
}

Raster make_follow_camera_pipeline() {
    Raster::RuntimeShader shader;
    const auto& vertex = ocarina::shader_library::follow_camera_vert_slang;
    const auto& fragment = ocarina::shader_library::follow_camera_frag_slang;
    shader.vertex.assign(vertex.begin(), vertex.end());
    shader.fragment.assign(fragment.begin(), fragment.end());
    shader.pushBytes = sizeof(GeometryPush);
    shader.uniformBytes = sizeof(FollowCameraUniforms);
    return Raster(std::move(shader), {.depthWrite = true, .compare = Raster::Compare::LessEqual,
                                      .blend = Raster::Blend::Opaque, .depthTest = true});
}

HardwareExecutor::Command draw_follow_camera(const Raster& pipeline, const HardwareImage& color,
                                             const HardwareImage& depth, bool clear, const FollowCameraMesh& mesh,
                                             const FollowCameraUniforms& uniforms, const HardwareImage& texture) {
    using namespace Gpu::Stages;
    const GeometryPush push{.strideWords = static_cast<uint32_t>(mesh.vertices.getElementSize() / 4),
                            .indexBytes = static_cast<uint32_t>(mesh.indices.getElementSize())};
    // Non-indexed rasterization preserves the corner number used for both coverage
    // and the fragment shader's independent, perspective-correct UV projection.
    const std::array packets{Raster::IndirectPacket{mesh.indexCount, 1, 0, 0}};
    const Raster::IndirectDrawInfo info{
        .draw = {.color = color, .depth = depth, .clear = clear, .clearColor = {0, 0, 0, 0}, .clearDepth = 1.f},
        .commands = HardwareBuffer(packets, HardwareBuffer::Usage::RasterIndirect),
        .count = 1};
    const auto vertices = index32(mesh.vertices.storeReadDescriptor(), offsetof(GeometryPush, vertices));
    const auto indices = index32(mesh.indices.storeReadDescriptor(), offsetof(GeometryPush, indices));
    const auto record = [&](const auto& bindings) {
        return pipeline.drawIndirect(info, parameterBytes(push), bindings, parameterBytes(uniforms));
    };
    if (!uniforms.textured) return record(std::array{vertices, indices});
    return record(std::array{vertices, indices, index32(texture.storeSampledDescriptor(),
                                                        offsetof(FollowCameraUniforms, textureIndex), Target::Uniform)});
}

}  // namespace Corona::Systems::OpticsDetail
