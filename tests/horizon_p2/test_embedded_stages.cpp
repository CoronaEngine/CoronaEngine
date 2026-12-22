#include "systems/common/shader_layouts.h"
#include "../horizon_baseline/offscreen_io.h"
#include "../horizon_baseline/timing/flush.h"

#include "corona_spirv/ui_input.hpp"
#include "corona_spirv/ui_quad_frag.hpp"
#include "corona_spirv/optics_ui_warp.hpp"
#include "corona_spirv/optics_composite.hpp"
#include "corona_spirv/composite.hpp"
#include "corona_spirv/image_readback.hpp"

namespace {
using namespace Corona::Offscreen;
using namespace Corona::Gpu::Stages;
namespace spv = Corona::Spirv;

struct Vertex {
    float xy[2], uv[2], color[4]{0.8f, 0.6f, 0.9f, 0.5f};
};
static_assert(sizeof(Vertex) == 32 && offsetof(Vertex, xy) == 0 &&
              offsetof(Vertex, uv) == 8 && offsetof(Vertex, color) == 16);

Raster uiPipeline() {
    using Format = Raster::VertexFormat;
    Raster::RuntimeShader shader;
    shader.vertex.assign(spv::ui_input.begin(), spv::ui_input.end());
    shader.fragment.assign(spv::ui_quad_frag.begin(), spv::ui_quad_frag.end());
    shader.uniformBytes = sizeof(DrawUniforms);
    shader.vertexStride = sizeof(Vertex);
    shader.vertexAttributes = {{0, offsetof(Vertex, xy), Format::Float2},
                               {1, offsetof(Vertex, uv), Format::Float2},
                               {2, offsetof(Vertex, color), Format::Float4}};
    return Raster(std::move(shader), {.depthWrite = false, .blend = Raster::Blend::Alpha, .depthTest = false});
}

template<typename Push>
Compute pipeline(std::span<const uint32_t> words) {
    return Compute(computeStage<Push>(words));
}

void run(const fs::path& out) {
    const auto start = Clock::now();
    const auto textureData = read_words(out / "texture.rgba8", 3 * 3 * 4);
    const auto background = read_words(out / "background.rgba16f", w * h * 8);
    const Image texture(3, 3, Image::Format::RGBA8_SRGB);
    const Image ui = layer(), warped = layer(), optics = layer(), linear = layer(), srgb = layer();
    const Buffer packed(w * h, 4, Buffer::Usage::StorageBuffer);
    const Vertex quad[]{{{0, 0}, {0, 0}}, {{w, 0}, {1, 0}}, {{w, h}, {1, 1}}, {{0, h}, {0, 1}}};
    const uint16_t indices[]{0, 1, 2, 0, 2, 3};
    Raster::DrawInfo draw{ui, {}, Buffer(quad, Buffer::Usage::VertexBuffer),
                          Buffer(indices, Buffer::Usage::IndexBuffer), 6};
    draw.index32 = false;
    draw.clear = true;
    draw.clearColor = {0, 0, 0, 0};
    const auto raster = uiPipeline();
    const auto warp = pipeline<WarpPush>(spv::optics_ui_warp);
    const auto overlay = pipeline<OverlayPush>(spv::optics_composite);
    const auto display = pipeline<DisplayPush>(spv::composite);
    const auto screenshot = pipeline<ReadbackPush>(spv::image_readback);
    const auto groups = groups8x8(w, h);

    // Exactly the P0 inputs. Exercise both descriptor patch targets, including
    // in-place composition, without loading any SPIR-V from the working directory.
    const DrawUniforms uniforms{{2.f / w, 2.f / h}, {-1, -1}, {2, 3, w - 3, h - 2}};
    const WarpPush calibration{.width = w, .height = h, .pitch = 8.f, .slant = .25f,
                               .phase = .125f, .parallax = 2.25f, .rgb = {-.25f, .5f, 1.25f, 0.f}};
    const OverlayPush blend{.width = w, .height = h};
    const ReadbackPush readback{.width = w, .height = h};
    const auto compose = [&](const Image& target, uint32_t encode) {
        const DisplayPush params{.width = w, .height = h, .bgWidth = w, .bgHeight = h,
                                 .fgWidth = w, .fgHeight = h, .viewportX = 5, .viewportY = 4,
                                 .viewportWidth = w - 10, .viewportHeight = h - 8,
                                 .opaque = 0, .encodeSrgb = encode};
        return display.dispatch(groups, parameterBytes(params), bindDisplay(optics, ui, target));
    };
    HardwareExecutor gpu;
    (gpu << texture.copyFrom(textureData.data())).commit().wait();
    const std::array frame{
        optics.copyFrom(background.data()),
        raster.drawIndexed(draw, {}, sampledTexture(texture), parameterBytes(uniforms)),
        warp.dispatch(groups, parameterBytes(calibration), bindWarp(ui, warped)),
        overlay.dispatch(groups, parameterBytes(blend), bindOverlay(optics, warped)),
        compose(linear, 0), compose(srgb, 1),
        screenshot.dispatch(groups, parameterBytes(readback), bindReadback(optics, packed))};
    capture(start, out, gpu, frame, ui, warped, optics, linear, srgb, packed);
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 2) throw std::invalid_argument("Expected results directory");
    run(argv[1]);
    flush_gpu_timestamps();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
