#pragma once

#include <systems/ui/vulk/quad_compositor.h>

struct ImDrawData;

namespace Corona::Systems {

// The renderer consumes ImGui draw data. ImGui's Vulkan renderer is never involved.
class ImGuiRenderer {
public:
    bool initialize();
    void shutdown();
    bool render(const ImDrawData& data, ViewportRenderResources& resources,
                const RasterPipeline<>& pipeline,
                std::uint32_t width, std::uint32_t height);

private:
    HardwareImage font_image_;
    Gpu::Queue font_executor_;
    Gpu::Submission font_receipt_;
    std::uint64_t font_texture_id_ = 0;
};

}  // namespace Corona::Systems
