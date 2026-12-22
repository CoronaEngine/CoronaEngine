#include <systems/ui/vulk/quad_compositor.h>
#include <systems/ui/ui_vertex.h>
#include <systems/common/shader_layouts.h>

#include <systems/ui/vulk/vulkan_backend.h>  // VulkanBackend::ensure_render_target
#include <horizon/core/logging.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

namespace Corona::Systems {

bool QuadCompositor::ensure_white_texture() {
    if (white_ready_) {
        return true;
    }

    white_image_ = HardwareImage(1, 1, HardwareImage::Format::RGBA8_SRGB, HardwareImage::Usage::SampledImage);
    if (!white_image_) {
        CFW_LOG_ERROR("QuadCompositor: failed to create 1x1 white texture");
        return false;
    }

    const unsigned char pixel[4] = {255, 255, 255, 255};
    white_upload_receipt_ = white_upload_executor_.stream() << white_image_.copyFrom(pixel) << Gpu::commit();
    white_ready_ = true;
    return true;
}

bool QuadCompositor::composite(
    std::span<const QuadDraw> quads,
    ViewportRenderResources& res,
    const RasterPipeline<>& pipeline,
    uint32_t target_width,
    uint32_t target_height,
    HardwareImage::Usage render_target_usage) {
    if (target_width == 0 || target_height == 0 || quads.size() > INT32_MAX / 4u) {
        return false;
    }

    if (!ensure_white_texture()) {
        return false;
    }
    res.executor.wait(white_upload_receipt_);
    for (const QuadDraw& q : quads) {
        if (q.texture != nullptr && q.texture_ready.serial != 0) {
            res.executor.wait(q.texture_ready);
        }
    }

    if (!VulkanBackend::ensure_render_target(res, target_width, target_height, render_target_usage)) {
        return false;
    }

    // --- Build merged vertex/index arrays (4 verts + 6 indices per quad) ---
    std::vector<UI::DrawVertex> vertices;
    vertices.reserve(quads.size() * 4);
    // Each quad uses local 16-bit indices and a base vertex in the merged buffer.
    std::vector<uint16_t> indices;
    indices.reserve(quads.size() * 6);

    for (const QuadDraw& q : quads) {
        const float x0 = q.dest_min.x;
        const float y0 = q.dest_min.y;
        const float x1 = q.dest_max.x;
        const float y1 = q.dest_max.y;
        const float u0 = q.uv_min.x;
        const float v0 = q.uv_min.y;
        const float u1 = q.uv_max.x;
        const float v1 = q.uv_max.y;
        const float cr = q.color.x;
        const float cg = q.color.y;
        const float cb = q.color.z;
        const float ca = q.color.w;

        auto push_vertex = [&](float px, float py, float pu, float pv) {
            vertices.push_back({{px, py}, {pu, pv}, {cr, cg, cb, ca}});
        };

        push_vertex(x0, y0, u0, v0);  // top-left
        push_vertex(x1, y0, u1, v0);  // top-right
        push_vertex(x1, y1, u1, v1);  // bottom-right
        push_vertex(x0, y1, u0, v1);  // bottom-left

        // Local indices (vertex_offset is applied per-draw below).
        indices.insert(indices.end(), {0u, 1u, 2u, 0u, 2u, 3u});
    }

    if (quads.empty()) {
        vertices.resize(3);
        indices = {0, 1, 2};
    }

    // --- Ensure buffer capacity, reallocate only when needed ---
    const size_t vtx_bytes = vertices.size() * sizeof(UI::DrawVertex);
    const size_t idx_bytes = indices.size() * sizeof(uint16_t);

    if (!res.vertex_buffer || res.vertex_buffer_capacity < vtx_bytes) {
        if (vertices.size() > UINT32_MAX - 256) return false;
        const auto count = static_cast<uint32_t>(vertices.size()) + 256;
        res.vertex_buffer = HardwareBuffer(count, sizeof(UI::DrawVertex), HardwareBuffer::Usage::VertexBuffer);
        res.vertex_buffer_capacity = size_t(count) * sizeof(UI::DrawVertex);
        if (!res.vertex_buffer) {
            CFW_LOG_ERROR("QuadCompositor: failed to allocate vertex buffer ({} bytes)", res.vertex_buffer_capacity);
            return false;
        }
    }

    if (!res.index_buffer || res.index_buffer_capacity < idx_bytes) {
        if (indices.size() > UINT32_MAX - 512) return false;
        const auto count = static_cast<uint32_t>(indices.size()) + 512;
        res.index_buffer = HardwareBuffer(count, sizeof(uint16_t), HardwareBuffer::Usage::IndexBuffer);
        res.index_buffer_capacity = size_t(count) * sizeof(uint16_t);
        if (!res.index_buffer) {
            CFW_LOG_ERROR("QuadCompositor: failed to allocate index buffer ({} bytes)", res.index_buffer_capacity);
            return false;
        }
    }

    res.executor.wait_completed(res.last_receipt);
    const bool vertex_write_ok = res.vertex_buffer.copyFromData(vertices.data(), vtx_bytes);
    const bool index_write_ok = res.index_buffer.copyFromData(indices.data(), idx_bytes);
    if (!vertex_write_ok || !index_write_ok) {
        CFW_LOG_ERROR("QuadCompositor: geometry upload failed vertex_ok={} index_ok={}",
                      vertex_write_ok, index_write_ok);
        return false;
    }

    auto stream = res.executor.stream();

    const float fb_w = static_cast<float>(target_width);
    const float fb_h = static_cast<float>(target_height);

    ::RasterPipeline<>::DrawInfo draw{res.render_target, {}, res.vertex_buffer, res.index_buffer, 6};
    draw.index32 = false;
    draw.clearColor = {0, 0, 0, 0};
    bool recorded = false;
    for (size_t i = 0; i < quads.size(); ++i) {
        const QuadDraw& q = quads[i];

        // Clip rect in target pixels (full target when unset).
        float cx0 = 0.0f, cy0 = 0.0f, cx1 = fb_w, cy1 = fb_h;
        if (q.has_clip) {
            cx0 = std::clamp(q.clip_rect.x, 0.0f, fb_w);
            cy0 = std::clamp(q.clip_rect.y, 0.0f, fb_h);
            cx1 = std::clamp(q.clip_rect.z, 0.0f, fb_w);
            cy1 = std::clamp(q.clip_rect.w, 0.0f, fb_h);
        }

        if (!(cx1 > cx0 && cy1 > cy0) || (q.texture && !*q.texture)) continue;
        const int32_t scissor_x = static_cast<int32_t>(std::floor(cx0));
        const int32_t scissor_y = static_cast<int32_t>(std::floor(cy0));
        const int32_t scissor_w = static_cast<int32_t>(std::ceil(cx1)) - scissor_x;
        const int32_t scissor_h = static_cast<int32_t>(std::ceil(cy1)) - scissor_y;
        if (scissor_w <= 0 || scissor_h <= 0) {
            continue;
        }

        const Gpu::Stages::DrawUniforms uniforms{
            {2.f / fb_w, 2.f / fb_h}, {-1.f, -1.f}, {cx0, cy0, cx1, cy1}};
        draw.clear = !recorded;
        draw.firstIndex = static_cast<uint32_t>(i * 6);
        draw.vertexOffset = static_cast<int32_t>(i * 4);
        draw.scissor = ::RasterPipeline<>::ScissorRect{
            scissor_x, scissor_y, uint32_t(scissor_w), uint32_t(scissor_h)};
        const auto& texture = q.texture ? *q.texture : white_image_;
        stream << pipeline.drawIndexed(draw, {}, Gpu::Stages::sampledTexture(texture),
                                       Gpu::Stages::parameterBytes(uniforms));
        recorded = true;
    }

    if (!recorded) {
        // Empty and fully clipped frames must retire the previous overlay. The
        // zero transform collapses the first triangle, leaving only the clear.
        draw.clear = true;
        draw.indexCount = 3;
        const Gpu::Stages::DrawUniforms empty{};
        stream << pipeline.drawIndexed(draw, {}, Gpu::Stages::sampledTexture(white_image_),
                                       Gpu::Stages::parameterBytes(empty));
    }

    res.last_receipt = stream << Gpu::commit();
    return true;
}

}  // namespace Corona::Systems
