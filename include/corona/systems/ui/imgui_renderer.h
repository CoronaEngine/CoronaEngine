#pragma once

#include <corona/systems/ui/quad_compositor.h>

struct ImDrawData;

namespace Corona::Systems {

// The renderer consumes ImGui draw data. ImGui's Vulkan renderer is never involved.
class ImGuiRenderer {
public:
    bool initialize();
    void shutdown();
    bool render(const ImDrawData& data, ViewportRenderResources& resources,
                Gpu::RasterPipeline<ui_quad_vert_slang_t, ui_quad_frag_slang_t>& pipeline,
                std::uint32_t width, std::uint32_t height);

private:
    Gpu::HardwareImage font_image_;
    Gpu::Queue font_executor_;
    Gpu::Submission font_receipt_;
    std::uint64_t font_texture_id_ = 0;
};

}  // namespace Corona::Systems
