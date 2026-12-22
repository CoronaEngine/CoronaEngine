#include "systems/common/shader_layouts.h"
#include "corona_spirv/ui_quad_vert.hpp"
#include "corona_spirv/ui_quad_frag.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace Corona::Gpu::Stages;
namespace spv = Corona::Spirv;
using Raster = RasterPipeline<>;
using Pixel = std::array<uint16_t, 4>;
constexpr uint32_t width = 9, height = 7;
constexpr uint32_t base = 65536u + 4u;

struct Vertex {
    float pos[2], uv[2], color[4]{1, 1, 1, 0.5f};
};
static_assert(sizeof(Vertex) == 32 && offsetof(Vertex, pos) == 0 &&
              offsetof(Vertex, uv) == 8 && offsetof(Vertex, color) == 16);

Raster pipeline() {
    Raster::RuntimeShader stages;
    stages.vertex.assign(spv::ui_quad_vert.begin(), spv::ui_quad_vert.end());
    stages.fragment.assign(spv::ui_quad_frag.begin(), spv::ui_quad_frag.end());
    stages.uniformBytes = sizeof(DrawUniforms);
    stages.vertexStride = sizeof(Vertex);
    using Format = Raster::VertexFormat;
    stages.vertexAttributes = {{0, 0, Format::Float2}, {1, 8, Format::Float2}, {2, 16, Format::Float4}};
    return Raster(std::move(stages), {.depthWrite = false, .blend = Raster::Blend::Alpha, .depthTest = false});
}

// Both index widths address the same quad. Neither stream begins at index zero.
template<class Index>
HardwareBuffer indices(Index first) {
    const std::array<Index, 12> data{0, 1, 2, 0, 0, 0, first, Index(first + 1), Index(first + 2),
                                     first, Index(first + 2), Index(first + 3)};
    return HardwareBuffer(data, HardwareBuffer::Usage::IndexBuffer);
}

void check_frame(const HardwareBuffer& readback, bool empty) {
    std::array<Pixel, width * height> pixels{};
    if (!readback.copyToData(pixels)) throw std::runtime_error("UI readback failed");
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const bool red = !empty && x < 5 && y >= 1 && y < 5;
            const bool green = !empty && x >= 3 && x < 8 && y >= 2 && y < 6;
            constexpr uint16_t half = 0x3800, quarter = 0x3400, three_quarters = 0x3a00;
            Pixel expected{};
            if (red) expected[0] = green ? quarter : half;
            if (green) expected[1] = half;
            if (red || green) expected[3] = red && green ? three_quarters : half;
            if (pixels[y * width + x] != expected)
                throw std::runtime_error(empty ? "stale pixels in transparent frame" :
                    "incorrect UI clipping, blend or indexed offset");
        }
    }
}

void run() {
    std::vector<Vertex> verts(base + 4);
    verts[0] = {{0, 0}, {}, {}};
    verts[1] = {{1, 0}, {}, {}};
    verts[2] = {{0, 1}, {}, {}};
    verts[base] = {{0, 0}, {0, 0}};
    verts[base + 1] = {{width, 0}, {1, 0}};
    verts[base + 2] = {{width, height}, {1, 1}};
    verts[base + 3] = {{0, height}, {0, 1}};
    const HardwareBuffer vertices(verts, HardwareBuffer::Usage::VertexBuffer);
    const HardwareBuffer narrow = indices<uint16_t>(0);
    const HardwareBuffer wide = indices<uint32_t>(65536u);
    const HardwareImage red(1, 1, HardwareImage::Format::RGBA8_SRGB, HardwareImage::Usage::SampledImage);
    const HardwareImage green(1, 1, HardwareImage::Format::RGBA8_SRGB, HardwareImage::Usage::SampledImage);
    const HardwareImage target(width, height, HardwareImage::Format::RGBA16_FLOAT,
                               HardwareImage::Usage::SampledStorageImage);
    const auto painted = HardwareBuffer::readback(target.transferByteSize());
    const auto cleared = HardwareBuffer::readback(target.transferByteSize());
    const uint8_t r[]{255, 0, 0, 255}, g[]{0, 255, 0, 255};
    HardwareExecutor gpu;
    gpu << red.copyFrom(r) << green.copyFrom(g);
    const auto raster = pipeline();
    Raster::DrawInfo draw{target, {}, vertices, narrow, 6};
    draw.clearColor = {0, 0, 0, 0};
    draw.clear = true;
    draw.index32 = false;
    draw.firstIndex = 6;
    draw.vertexOffset = base;
    draw.scissor = Raster::ScissorRect{0, 1, width, 4};
    const DrawUniforms first{{2.f / width, 2.f / height}, {-1, -1}, {-3, -2, 5.25f, height}};
    gpu << raster.drawIndexed(draw, {}, sampledTexture(red), parameterBytes(first));

    draw.clear = false;
    draw.indices = wide;
    draw.index32 = true;
    draw.vertexOffset = 4;
    draw.scissor.reset();
    const DrawUniforms second{{2.f / width, 2.f / height}, {-1, -1}, {3.25f, 2.25f, 8.25f, 6.25f}};
    gpu << raster.drawIndexed(draw, {}, sampledTexture(green), parameterBytes(second)) << target.copyTo(painted);

    // The only command left after callbacks and invalid textures is a transparent triangle.
    draw.clear = true;
    draw.indices = narrow;
    draw.index32 = false;
    draw.indexCount = 3;
    draw.firstIndex = 0;
    draw.vertexOffset = 0;
    const DrawUniforms empty{{2.f / width, 2.f / height}, {-1, -1}, {0, 0, width, height}};
    gpu << raster.drawIndexed(draw, {}, sampledTexture(red), parameterBytes(empty)) << target.copyTo(cleared);
    gpu.commit().wait();
    check_frame(painted, false);
    check_frame(cleared, true);
}
} // namespace

int main() try {
    run();
    std::cout << "PASS: UI indexed draws, offsets, scissors, alpha blend and transparent frame\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
