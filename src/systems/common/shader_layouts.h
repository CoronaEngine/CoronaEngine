#pragma once

#include <Horizon.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <utility>

// Host mirrors of the stage parameters. Descriptor fields reserve four bytes,
// including when the backend could otherwise patch a full buffer address.
namespace Corona::Gpu::Stages {
using Pipeline = ::ComputePipeline<>;
using Target = Pipeline::Target;
using Binding = Pipeline::Binding;
static_assert(RuntimeShaderLayout::sampledImageSet == 0 && RuntimeShaderLayout::storageBufferSet == 1 &&
              RuntimeShaderLayout::storageImageSet == 2 && RuntimeShaderLayout::tableBinding == 0);
static_assert(RuntimeShaderLayout::parameterSet == 3 && RuntimeShaderLayout::uniformBinding == 0 &&
              RuntimeShaderLayout::sceneBinding == 1);

struct DisplayPush {
    uint32_t background{}, foreground{}, output{};
    uint32_t width, height, bgWidth, bgHeight, fgWidth, fgHeight;
    uint32_t viewportX, viewportY, viewportWidth, viewportHeight;
    uint32_t opaque, encodeSrgb;
};
static_assert(sizeof(DisplayPush) == 60 && offsetof(DisplayPush, background) == 0 &&
              offsetof(DisplayPush, foreground) == 4 && offsetof(DisplayPush, output) == 8 &&
              offsetof(DisplayPush, width) == 12 && offsetof(DisplayPush, height) == 16 &&
              offsetof(DisplayPush, bgWidth) == 20 && offsetof(DisplayPush, bgHeight) == 24 &&
              offsetof(DisplayPush, fgWidth) == 28 && offsetof(DisplayPush, fgHeight) == 32 &&
              offsetof(DisplayPush, viewportX) == 36 && offsetof(DisplayPush, viewportY) == 40 &&
              offsetof(DisplayPush, viewportWidth) == 44 && offsetof(DisplayPush, viewportHeight) == 48 &&
              offsetof(DisplayPush, opaque) == 52 && offsetof(DisplayPush, encodeSrgb) == 56);

struct OverlayPush {
    uint32_t background{}, foreground{}, output{};
    uint32_t width, height;
};
static_assert(sizeof(OverlayPush) == 20 && offsetof(OverlayPush, background) == 0 &&
              offsetof(OverlayPush, foreground) == 4 && offsetof(OverlayPush, output) == 8 &&
              offsetof(OverlayPush, width) == 12 && offsetof(OverlayPush, height) == 16);

struct alignas(16) WarpPush {
    uint32_t input{}, output{};
    uint32_t width, height;
    float pitch, slant, phase, parallax;
    float rgb[4];
};
static_assert(sizeof(WarpPush) == 48 && offsetof(WarpPush, input) == 0 && offsetof(WarpPush, output) == 4 &&
              offsetof(WarpPush, width) == 8 && offsetof(WarpPush, height) == 12 &&
              offsetof(WarpPush, pitch) == 16 && offsetof(WarpPush, slant) == 20 &&
              offsetof(WarpPush, phase) == 24 && offsetof(WarpPush, parallax) == 28 &&
              offsetof(WarpPush, rgb) == 32);

struct ReadbackPush {
    uint32_t input{}, pixels{};
    uint32_t width, height;
};
static_assert(sizeof(ReadbackPush) == 16 && offsetof(ReadbackPush, input) == 0 &&
              offsetof(ReadbackPush, pixels) == 4 && offsetof(ReadbackPush, width) == 8 &&
              offsetof(ReadbackPush, height) == 12);

struct alignas(16) DrawUniforms {
    float scale[2], translate[2], clipRect[4];
    uint32_t textureIndex{}, padding[3]{};
};
static_assert(sizeof(DrawUniforms) == 48 && offsetof(DrawUniforms, scale) == 0 &&
              offsetof(DrawUniforms, translate) == 8 && offsetof(DrawUniforms, clipRect) == 16 &&
              offsetof(DrawUniforms, textureIndex) == 32);

template<typename Params>
[[nodiscard]] inline auto parameterBytes(const Params& params) {
    static_assert(std::is_standard_layout_v<Params> && std::is_trivially_copyable_v<Params>);
    return std::as_bytes(std::span{&params, 1});
}

[[nodiscard]] inline Binding index32(HardwareExecutor::Descriptor descriptor, uint32_t offset,
                                     Target target = Target::Push) {
    return {.descriptor = std::move(descriptor), .target = target, .offset = offset,
            .bufferOffset = 0, .narrowIndex = true, .indexMask = 0};
}

[[nodiscard]] inline auto sampledTexture(const HardwareImage& texture) {
    return std::array{index32(texture.storeSampledDescriptor(), offsetof(DrawUniforms, textureIndex), Target::Uniform)};
}

[[nodiscard]] inline auto bindDisplay(const HardwareImage& background, const HardwareImage& foreground,
                                      const HardwareImage& output) {
    return std::array{index32(background.storeReadDescriptor(), offsetof(DisplayPush, background)),
                      index32(foreground.storeReadDescriptor(), offsetof(DisplayPush, foreground)),
                      index32(output.storeWriteDescriptor(), offsetof(DisplayPush, output))};
}

[[nodiscard]] inline auto bindOverlay(const HardwareImage& canvas, const HardwareImage& foreground) {
    return std::array{index32(canvas.storeReadWriteDescriptor(), offsetof(OverlayPush, background)),
                      index32(foreground.storeReadDescriptor(), offsetof(OverlayPush, foreground)),
                      index32(canvas.storeReadWriteDescriptor(), offsetof(OverlayPush, output))};
}

[[nodiscard]] inline auto bindWarp(const HardwareImage& input, const HardwareImage& output) {
    return std::array{index32(input.storeReadDescriptor(), offsetof(WarpPush, input)),
                      index32(output.storeWriteDescriptor(), offsetof(WarpPush, output))};
}

[[nodiscard]] inline auto bindReadback(const HardwareImage& input, const HardwareBuffer& pixels) {
    return std::array{index32(input.storeReadDescriptor(), offsetof(ReadbackPush, input)),
                      index32(pixels.storeWriteDescriptor(), offsetof(ReadbackPush, pixels))};
}

template<typename Push>
[[nodiscard]] inline Pipeline::RuntimeShader computeStage(std::span<const uint32_t> words) {
    return {.spirv = {words.begin(), words.end()}, .pushBytes = sizeof(Push)};
}

// These four SPIR-V stages accept group counts. Ocarina kernels take logical extents.
[[nodiscard]] inline ktm::uvec3 groups8x8(uint32_t width, uint32_t height) {
    const auto groups = [](uint32_t n) { return n / 8u + (n % 8u != 0u); };
    return {groups(width), groups(height), 1u};
}
}  // namespace Corona::Gpu::Stages
