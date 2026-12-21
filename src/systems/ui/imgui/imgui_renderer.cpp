#include <systems/ui/imgui/imgui_renderer.h>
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
    RasterPipeline<ui_quad_vert_slang_t, ui_quad_frag_slang_t>& pipeline,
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
    pipeline.outColor = resources.render_target;
    auto stream = resources.executor.stream();
    bool load = false;
    std::unordered_set<ImTextureID> retained;
    using Pipeline = RasterPipeline<ui_quad_vert_slang_t, ui_quad_frag_slang_t>;
    struct Float2 { float x, y; };
    struct Float4 { float x, y, z, w; };
    for (std::size_t i = 0; i < packet.commands.size(); ++i) {
        const auto& command = packet.commands[i];
        if (command.source_command) {
            if (command.source_command->UserCallback != ImDrawCallback_ResetRenderState)
                command.source_command->UserCallback(command.source_list, command.source_command);
            pipeline.outColor = resources.render_target;
            continue;
        }
        const HardwareImage* texture = nullptr;
        if (command.texture == font_texture_id_) texture = &font_image_;
        else texture = UI::BrowserManager::instance().get_texture_image(command.texture);
        if (!texture) continue;  // A retired/unknown ID must not silently become a font texture.
        if (retained.insert(command.texture).second && command.texture != font_texture_id_) {
            const auto ready = UI::BrowserManager::instance().get_texture_upload_receipt(command.texture);
            if (ready.serial) resources.executor.wait(ready);
        }
        pipeline.draw.scale = packet.scale;
        pipeline.draw.translate = packet.translate;
        pipeline.draw.clipRect = command.clip;
        pipeline.draw.textureIndex = texture->storeSampledDescriptor();
        const std::array packets{::HeliconRasterPipeline<>::IndirectPacket{
            .vertexCount=command.count,.instanceCount=1,.firstIndex=command.first_index,.baseVertex=command.vertex_offset}};
        const auto packet_bytes = sizeof(::HeliconRasterPipeline<>::IndirectPacket);
        auto &indirect_slots = frame.indirect;
        if (indirect_slots.size() <= i) indirect_slots.emplace_back();
        auto &indirect = indirect_slots[static_cast<std::size_t>(i)];
        if (!indirect || indirect.getElementCount() * indirect.getElementSize() < packet_bytes) {
            indirect = ::HardwareBuffer(1, packet_bytes, ::HardwareBuffer::Usage::RasterIndirect);
        }
        if (!indirect.copyFromData(packets.data(), packet_bytes)) return false;
        stream << pipeline(frame.vertices, frame.indices, indirect, 1, {}, {}, {},
                           ::RasterPipeline<>::Pass{.loadColor=load});
        load = true;
    }
    frame.receipt = stream << Gpu::commit();
    resources.last_receipt = frame.receipt;
    return true;
}

}  // namespace Corona::Systems
