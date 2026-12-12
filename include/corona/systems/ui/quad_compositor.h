#pragma once

#include <corona/gpu.h>
#include "Codegen/ControlFlows.h"  // Horizon: GLSL()/HLSL() include macros
// clang-format off
#include SLANG(shaders/ui_quad_vert.slang)
#include SLANG(shaders/ui_quad_frag.slang)
// clang-format on

#include <cstddef>
#include <cstdint>
#include <array>
#include <span>
#include <vector>

namespace Corona::Systems {

struct UiGeometryFrame {
    HardwareBuffer vertices;
    HardwareBuffer indices;
    // One persistent indirect buffer per draw command, reused across frames.
    std::vector<HardwareBuffer> indirect;
    Gpu::Submission receipt;
};

// ============================================================================
// Per-window rendering resources (render target, executor, geometry buffers).
// Used by the main window and (Phase 7) secondary windows.
// ============================================================================
struct ViewportRenderResources {
    HardwareImage render_target;
    Gpu::Queue executor;
    HardwareBuffer vertex_buffer;
    HardwareBuffer index_buffer;
    size_t vertex_buffer_capacity = 0;
    size_t index_buffer_capacity = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool frame_ready = false;
    // Horizon 移除了 HardwareExecutor::last_receipt()，生产者自己记住最后一次提交：
    // 既用于 publish 时交给 Display 做跨线程 GPU 排序，也用于释放资源前排空。
    Gpu::Submission last_receipt;
    std::array<UiGeometryFrame, 3> imgui_frames;
    std::size_t imgui_frame_index = 0;
    // One persistent indirect buffer per quad; reused instead of allocated per frame.
    std::vector<HardwareBuffer> quad_indirect;
};

// One textured (or solid) quad to draw into the UI render target.
//   - texture == nullptr  -> a solid quad tinted by `color` (1x1 white texture is used)
//   - texture != nullptr  -> sample `texture` (e.g. a CEF panel); keep color = white for passthrough
//   - texture_ready carries the most recent upload receipt for sampled textures.
// Coordinates are in target pixels. The vertex color is gamma-corrected (pow 2.2) in
// the fragment shader, matching the existing ui_quad.frag behaviour.
struct QuadDraw {
    const HardwareImage* texture = nullptr;
    Gpu::Submission texture_ready;
    ktm::fvec2 dest_min = ktm::fvec2(0.0f, 0.0f);
    ktm::fvec2 dest_max = ktm::fvec2(0.0f, 0.0f);
    ktm::fvec2 uv_min = ktm::fvec2(0.0f, 0.0f);
    ktm::fvec2 uv_max = ktm::fvec2(1.0f, 1.0f);
    ktm::fvec4 color = ktm::fvec4(1.0f, 1.0f, 1.0f, 1.0f);
    bool has_clip = false;
    ktm::fvec4 clip_rect = ktm::fvec4(0.0f, 0.0f, 0.0f, 0.0f);  // x0,y0,x1,y1 target px (used when has_clip)
};

class QuadCompositor {
   public:
    QuadCompositor() = default;

    // Render `quads` into `res`'s render target (created/resized as needed) using the
    // supplied UI quad pipeline, then submit. Returns true if any draw was recorded.
    // Mirrors VulkanBackend's submit machinery.
    bool composite(std::span<const QuadDraw> quads,
                   ViewportRenderResources& res,
                   RasterPipeline<ui_quad_vert_slang_t, ui_quad_frag_slang_t>& pipeline,
                   uint32_t target_width,
                   uint32_t target_height,
                   HardwareImage::Usage render_target_usage = HardwareImage::Usage::SampledImage);

   private:
    // Lazily create + upload the 1x1 white texture used for solid (non-textured) quads.
    bool ensure_white_texture();

    HardwareImage white_image_;
    Gpu::Queue white_upload_executor_;
    Gpu::Submission white_upload_receipt_;
    bool white_ready_ = false;
};

}  // namespace Corona::Systems
