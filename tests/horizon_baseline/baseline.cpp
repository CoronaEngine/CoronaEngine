#include "offscreen_io.h"

using namespace Corona::Offscreen;
namespace {
const ktm::uvec3 groups{(w + 7) / 8, (h + 7) / 8, 1};

auto bytes(const auto& params) { return std::as_bytes(std::span{&params, 1}); }

Compute::Binding slot(HardwareExecutor::Descriptor resource, uint32_t offset,
                      Compute::Target target = Compute::Target::Push) {
    return {.descriptor = std::move(resource), .target = target, .offset = offset, .narrowIndex = true};
}

struct Vertex { float x, y, u, v; float color[4]{0.8f, 0.6f, 0.9f, 0.5f}; };
struct alignas(16) DrawUniforms {
    float scale[2]{2.f / w, 2.f / h}, translate[2]{-1, -1}, clip[4]{2, 3, w - 3, h - 2};
    uint32_t textureIndex{};
};
struct Warp {
    uint32_t input{}, output{}, width{w}, height{h};
    float pitch{8}, slant{0.25f}, phase{0.125f}, parallax{2.25f}, rgb[4]{-0.25f, 0.5f, 1.25f, 0};
};
static_assert(sizeof(Vertex) == 32 && sizeof(DrawUniforms) == 48 && offsetof(DrawUniforms, textureIndex) == 32);
static_assert(sizeof(Warp) == 48 && offsetof(Warp, rgb) == 32);

Raster ui_pipeline() {
    Raster::RuntimeShader shader;
    shader.vertex = read_words("ui_vertex.spv");
    shader.fragment = read_words("ui_fragment.spv");
    shader.uniformBytes = sizeof(DrawUniforms);
    shader.vertexStride = sizeof(Vertex);
    using Format = Raster::VertexFormat;
    shader.vertexAttributes = {{0, 0, Format::Float2}, {1, 8, Format::Float2}, {2, 16, Format::Float4}};
    return Raster(std::move(shader), {.depthWrite = false, .blend = Raster::Blend::Alpha, .depthTest = false});
}

} // namespace

int main(int argc, char** argv) try {
    if (argc != 2) throw std::invalid_argument("Expected results directory");
    const auto start = Clock::now();
    const fs::path out = argv[1];
    const auto texture_data = read_words(out / "texture.rgba8", 3 * 3 * 4);
    const auto background = read_words(out / "background.rgba16f", w * h * 8);
    const Vertex quad[]{{0, 0, 0, 0}, {w, 0, 1, 0}, {w, h, 1, 1}, {0, h, 0, 1}};
    const uint16_t indices[]{0, 1, 2, 0, 2, 3};
    const Image texture(3, 3, Image::Format::RGBA8_SRGB);
    const Image ui = layer(), warped = layer(), optics = layer(), linear = layer(), srgb = layer();
    const auto raster = ui_pipeline();
    Raster::DrawInfo draw{ui, {}, Buffer(quad, Buffer::Usage::VertexBuffer),
                          Buffer(indices, Buffer::Usage::IndexBuffer), 6};
    draw.index32 = false;
    draw.clearColor = {0, 0, 0, 0};
    const std::array texture_binding{slot(texture.storeSampledDescriptor(), offsetof(DrawUniforms, textureIndex),
                                          Compute::Target::Uniform)};
    const Compute warp({.spirv = read_words("optics_ui_warp.spv"), .pushBytes = sizeof(Warp)});
    const Compute overlay({.spirv = read_words("optics_composite.spv"), .pushBytes = 20});
    const Compute display({.spirv = read_words("composite.spv"), .pushBytes = 60});
    const Compute screenshot({.spirv = read_words("image_readback.spv"), .pushBytes = 16});
    const Buffer packed(w * h, 4, Buffer::Usage::StorageBuffer);

    // Match the engine's in-place Optics compose and its separate Display pass.
    const auto compose = [&](const Image& output, uint32_t encode) {
        const uint32_t pc[]{0, 0, 0, w, h, w, h, w, h, 5, 4, w - 10, h - 8, 0, encode};
        const std::array bindings{slot(optics.storeReadDescriptor(), 0), slot(ui.storeReadDescriptor(), 4),
                                  slot(output.storeWriteDescriptor(), 8)};
        return display.dispatch(groups, bytes(pc), bindings);
    };
    const std::array warp_slots{slot(ui.storeReadDescriptor(), 0), slot(warped.storeWriteDescriptor(), 4)};
    const std::array optics_slots{slot(optics.storeReadWriteDescriptor(), 0), slot(warped.storeReadDescriptor(), 4),
                                  slot(optics.storeReadWriteDescriptor(), 8)};
    const std::array read_slots{slot(optics.storeReadDescriptor(), 0), slot(packed.storeWriteDescriptor(), 4)};
    const uint32_t overlay_pc[]{0, 0, 0, w, h}, screenshot_pc[]{0, 0, w, h};
    HardwareExecutor gpu;
    (gpu << texture.copyFrom(texture_data.data())).commit().wait();
    const std::array frame{
        optics.copyFrom(background.data()),
        raster.drawIndexed(draw, {}, texture_binding, bytes(DrawUniforms{})),
        warp.dispatch(groups, bytes(Warp{}), warp_slots),
        overlay.dispatch(groups, bytes(overlay_pc), optics_slots),
        compose(linear, 0), compose(srgb, 1),
        screenshot.dispatch(groups, bytes(screenshot_pc), read_slots)};
    capture(start, out, gpu, frame, ui, warped, optics, linear, srgb, packed);
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Horizon offscreen baseline failed: " << e.what() << '\n';
    return 1;
}
