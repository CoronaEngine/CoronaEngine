#include <systems/ui/imgui/imgui_renderer.h>
#include <systems/common/shader_layouts.h>
#include <systems/ui/vulk/vulkan_backend.h>

#include "imgui_draw_packet.h"
#include "cef/browser_manager.h"
#include <horizon/core/logging.h>

#include <span>
#include <unordered_set>

namespace Corona::Systems {
namespace {
bool upload_geometry(HardwareBuffer& buffer, std::span<const std::byte> bytes,
    std::uint32_t stride, HardwareBuffer::Usage usage) {
    if (!buffer || buffer.getElementCount() * buffer.getElementSize() < bytes.size()) {
        const auto count = bytes.size() / stride;
        if (count > UINT32_MAX - 256) return false;
        buffer = HardwareBuffer(static_cast<uint32_t>(count) + 256, stride, usage);
    }
    return buffer && buffer.copyFromData(bytes.data(), bytes.size());
}
}

bool ImGuiRenderer::initialize() {
    auto& io = ImGui::GetIO();
    io.BackendRendererName = "Corona.Horizon";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasViewports;
    io.BackendFlags &= ~ImGuiBackendFlags_RendererHasTextures;
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    if (!pixels || width <= 0 || height <= 0) return false;
    font_image_ = HardwareImage(width, height, HardwareImage::Format::RGBA8_SRGB, HardwareImage::Usage::SampledImage);
    if (!font_image_) return false;
    font_receipt_ = font_executor_.stream() << font_image_.copyFrom(pixels) << Gpu::commit();
    font_texture_id_ = 2;
    io.Fonts->SetTexID(font_texture_id_);
    return true;
}

void ImGuiRenderer::shutdown() {
    if (font_receipt_.serial) font_executor_.wait_completed(font_receipt_);
    if (ImGui::GetCurrentContext()) {
        ImGui::GetIO().Fonts->SetTexID(0);
        ImGui::GetIO().BackendRendererName = nullptr;
        ImGui::GetIO().BackendFlags &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasViewports);
    }
    font_image_ = {};
    font_receipt_ = {};
    font_texture_id_ = 0;
}

bool ImGuiRenderer::render(const ImDrawData& data, ViewportRenderResources& resources,
    const RasterPipeline<>& pipeline,
    std::uint32_t width, std::uint32_t height) {
    if (!font_image_ || width == 0 || height == 0 || data.DisplaySize.x <= 0 || data.DisplaySize.y <= 0) return false;
    auto packet = UI::build_imgui_draw_packet(data, width, height);
    auto& frame = resources.imgui_frames[resources.imgui_frame_index++ % resources.imgui_frames.size()];
    // Wait for the previous GPU read before overwriting mapped geometry.
    if (frame.receipt.serial) resources.executor.wait_completed(frame.receipt);
    resources.executor.wait(font_receipt_);

    // Always record a transparent triangle so even callback-only/retired-texture
    // frames clear the attachment. Preserve all user callbacks in their original order.
    const auto clear_vertex = static_cast<std::int32_t>(packet.vertices.size());
    const auto clear_index = static_cast<std::uint32_t>(packet.indices.size());
    packet.vertices.insert(packet.vertices.end(), {
        {{0, 0}, {0, 0}, {0, 0, 0, 0}}, {{1, 0}, {0, 0}, {0, 0, 0, 0}}, {{0, 1}, {0, 0}, {0, 0, 0, 0}}});
    packet.indices.insert(packet.indices.end(), {0, 1, 2});
    packet.commands.push_back({3, clear_index, clear_vertex, font_texture_id_, {0, 0, static_cast<float>(width), static_cast<float>(height)}});

    const auto vertices = std::as_bytes(std::span(packet.vertices));
    const auto indices = std::as_bytes(std::span(packet.indices));
    // Reuse the completed ring slot, growing only when necessary. No submitted
    // buffer is modified while Horizon can still read it.
    if (!upload_geometry(frame.vertices, vertices, sizeof(UI::ImGuiGpuVertex), HardwareBuffer::Usage::VertexBuffer) ||
        !upload_geometry(frame.indices, indices, sizeof(ImDrawIdx), HardwareBuffer::Usage::IndexBuffer)) return false;
    ::RasterPipeline<>::DrawInfo draw{resources.render_target, {}, frame.vertices, frame.indices};
    draw.index32 = sizeof(ImDrawIdx) == 4;
    draw.clear = true;
    draw.clearColor = {0, 0, 0, 0};
    auto stream = resources.executor.stream();
    std::unordered_set<ImTextureID> retained;
    for (const auto& command : packet.commands) {
        if (command.source_command) {
            if (command.source_command->UserCallback != ImDrawCallback_ResetRenderState)
                command.source_command->UserCallback(command.source_list, command.source_command);
            continue;
        }
        const HardwareImage* texture = nullptr;
        if (command.texture == font_texture_id_) texture = &font_image_;
        else texture = UI::BrowserManager::instance().get_texture_image(command.texture);
        if (!texture || !*texture) continue;  // A retired/unknown ID must not silently become a font texture.
        if (retained.insert(command.texture).second && command.texture != font_texture_id_) {
            const auto ready = UI::BrowserManager::instance().get_texture_upload_receipt(command.texture);
            if (ready.serial) resources.executor.wait(ready);
        }
        const Gpu::Stages::DrawUniforms uniforms{
            {packet.scale[0], packet.scale[1]}, {packet.translate[0], packet.translate[1]},
            {command.clip[0], command.clip[1], command.clip[2], command.clip[3]}};
        draw.indexCount = command.count;
        draw.firstIndex = command.first_index;
        draw.vertexOffset = command.vertex_offset;
        stream << pipeline.drawIndexed(draw, {}, Gpu::Stages::sampledTexture(*texture),
                                       Gpu::Stages::parameterBytes(uniforms));
        draw.clear = false;
    }
    frame.receipt = stream << Gpu::commit();
    resources.last_receipt = frame.receipt;
    return true;
}

}  // namespace Corona::Systems
