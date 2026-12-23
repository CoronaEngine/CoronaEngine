#include "systems/optics/follow_camera.h"
#include "systems/common/shader_layouts.h"
#include "corona_spirv/optics_ui_warp.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {
using namespace Corona::Systems::OpticsDetail;
using Buffer = HardwareBuffer;
using Image = HardwareImage;
constexpr uint32_t side = 32;
constexpr std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

struct Vertex {
    float x, y, z;
    float normal[3];
    float u, v;
};
static_assert(sizeof(Vertex) == 32 && offsetof(Vertex, u) == 24);

using HalfPixel = std::array<uint16_t, 4>;
constexpr uint16_t one = 0x3c00;
constexpr HalfPixel red{one, 0, 0, one}, blue{0, 0, one, one}, transparent{};

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void run() {
    HardwareExecutor gpu;
    const auto pipeline = make_follow_camera_pipeline();
    const Image color(side, side, Image::Format::RGBA16_FLOAT, Image::Usage::SampledStorageImage);
    const Image depth(side, side, Image::Format::D32_FLOAT, Image::Usage::DepthImage);
    const Image texture(4, 1, Image::Format::RGBA8_UNORM);
    const uint8_t texels[]{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255};
    gpu << texture.copyFrom(texels);

    std::array<HalfPixel, side * side> pixels;
    const auto staging = Buffer::readback(sizeof(pixels));
    const auto read = [&](const Image& target) {
        (gpu << target.copyTo(staging)).commit().wait();
        require(staging.copyToData(pixels), "Cannot read follow-camera target");
    };
    const auto pixel = [&](uint32_t x, uint32_t y) { return pixels[y * side + x]; };
    FollowCameraUniforms uniforms{identity, identity, {1, 0, 0, 1}, {side, side}};
    const auto draw = [&](const FollowCameraMesh& mesh, bool clear) {
        gpu << draw_follow_camera(pipeline, color, depth, clear, mesh, uniforms,
                                  uniforms.textured ? texture : Image{});
    };

    constexpr auto storage = Buffer::Usage::StorageBuffer;
    const Vertex triangle[]{{-1, -1, 0, {}, 0, 0}, {1, -1, 0, {}, 1, 0}, {-1, 1, 0, {}, 0, 1}};
    // A poisoned fourth element must stay outside the draw packet.
    const uint16_t indices[]{2, 0, 1, 0xffff};
    const FollowCameraMesh single{Buffer(triangle, storage), Buffer(indices, storage), 3};
    require(single.matches(single.vertices, single.indices, 3, 2), "Valid padded triangle rejected");
    require(!single.matches(single.vertices, single.indices, 3, 3), "Invalid vertex range accepted");
    const uint16_t shortIndices[]{2, 0, 1};
    const FollowCameraMesh unpadded{single.vertices, Buffer(shortIndices, storage), 3};
    require(!unpadded.matches(unpadded.vertices, unpadded.indices, 3, 2), "Missing uint16 padding accepted");
    bool rejected = false;
    try {
        draw({Buffer(triangle, Buffer::Usage::VertexBuffer), single.indices, 3}, true);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "A vertex-only buffer cannot serve as a shader storage descriptor");

    uniforms.model[14] = .25f;
    draw(single, true);
    uniforms.model[14] = .75f;
    uniforms.tint = {0, 1, 0, 1};
    draw(single, false);
    read(color);
    require(pixel(8, 8) == red && pixel(24, 24) == transparent, "First clear or near/far depth load failed");
    uniforms.model[14] = .25f;
    uniforms.tint = {0, 0, 1, .5f};
    draw(single, false);
    read(color);
    require(pixel(8, 8) == HalfPixel{0, 0, one, 0x3800}, "Equal depth must overwrite without alpha blending");

    const uint16_t collapsed[]{0, 0, 0, 0};
    draw({single.vertices, Buffer(collapsed, storage), 3}, true);
    read(color);
    require(pixel(8, 8) == transparent, "Degenerate triangle left coverage");
    uniforms.viewProjection[0] = 0;
    draw(single, true);
    read(color);
    require(pixel(8, 8) == transparent, "Zero-area texture projection produced color");
    uniforms.viewProjection = identity;

    // Column-major rotation followed by unequal x/y translation changes the covered half.
    uniforms.model = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, .25f, -.125f, .25f, 1};
    uniforms.tint = {1, 0, 0, 1};
    draw(single, true);
    read(color);
    require(pixel(24, 6) == red && pixel(6, 22) == transparent, "Model rotation/translation changed");

    uniforms.model = identity;
    uniforms.model[14] = .5f;
    uniforms.tint = {1, 1, 1, 1};
    uniforms.textured = 1;
    uniforms.viewProjection[12] = .25f;
    uniforms.viewProjection[3] = .5f;
    draw(single, true);
    read(color);
    // x_ndc = (x + .25) / (1 + .5*x). At pixel 9.5 the recovered u is .227,
    // while ordinary interpolated UVs would sample the second texel.
    require(pixel(9, 5) == red, "Inverse-W projected texture coordinates changed");

    const Vertex quad[]{{-1, -1, 0, {}, .125f, 0}, {1, -1, 0, {}, .125f, 0}, {-1, 1, 0, {}, .125f, 0},
                        {1, 1, 0, {}, .625f, 0}, {-1, 1, 0, {}, .625f, 0}, {1, -1, 0, {}, .625f, 0}};
    const uint32_t corners[]{2, 0, 1, 5, 3, 4};
    const FollowCameraMesh lod{Buffer(quad, storage), Buffer(corners, storage), 6};
    require(lod.matches(lod.vertices, lod.indices, 6, 5), "Valid uint32 LOD rejected");
    require(!lod.matches(single.vertices, lod.indices, 6, 5) &&
            !lod.matches(lod.vertices, single.indices, 6, 5), "Mixed LOD storage accepted");
    uniforms.viewProjection = identity;
    draw(lod, true);

    using namespace Corona::Gpu::Stages;
    const Pipeline warp(computeStage<WarpPush>(Corona::Spirv::optics_ui_warp));
    const Image warped(side, side, Image::Format::RGBA16_FLOAT, Image::Usage::SampledStorageImage);
    const WarpPush calibration{.width = side, .height = side, .pitch = 8.f, .slant = .25f,
                               .phase = .375f, .parallax = 16.f, .rgb = {-.25f, .5f, 1.25f, 0.f}};
    gpu << warp.dispatch(groups8x8(side, side), parameterBytes(calibration), bindWarp(color, warped));
    read(color);
    require(pixel(20, 8) == red && pixel(26, 8) == blue, "Wrong 32-bit corner or triangle number");
    read(warped);
    require(pixel(20, 8) == blue, "Green phase should move the sample six pixels right");

    // Emulate a skinning write into the same LOD's vertex buffer. Even a draw
    // recorded before the copy must consume the new positions and UVs.
    const auto recorded = draw_follow_camera(pipeline, color, depth, true, single, uniforms, texture);
    gpu << Buffer::upload(sizeof(triangle), quad + 3).copyTo(single.vertices) << recorded;
    read(color);
    require(pixel(8, 8) == transparent && pixel(24, 24) == blue, "Stale vertex data after GPU update");
}
}  // namespace

int main() try {
    run();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
