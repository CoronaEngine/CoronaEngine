#include <host/ui/vulk/vulkan_backend.h>
#include <host/ui/ui_vertex.h>
#include <systems/common/shader_layouts.h>
#include "dsl/api/shader.h"
#include OCARINA_SHADER(shaders/ui_quad_vert.slang)
#include OCARINA_SHADER(shaders/ui_quad_frag.slang)
#include <systems/display/display_frame_commands.h>
#include <systems/display/display_surface_commands.h>

#include <horizon/core/logging.h>
#include <kernel/core/kernel_context.h>
#include <core/shared_data_hub.h>
#include <ecs/structural_commands.h>
#include <systems/display/default_surface.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace {

constexpr auto kUiRenderTargetUsage = HardwareImage::Usage::SampledStorageImage;

void sync_default_surface_camera_size(void* surface, uint32_t width, uint32_t height) {
    if (surface == nullptr || width == 0 || height == 0) {
        return;
    }

    // UI presentation must never wait for scene/camera locks. A renderer or
    // geometry writer can hold them for longer than a keyboard gesture.
    Corona::SharedDataHub::instance().set_default_surface(surface, width, height);
}

}  // namespace

namespace Corona::Systems {

VulkanBackend::VulkanBackend(SDL_Window* window)
    : window_(window) {
}

VulkanBackend::PerSurfaceRender* VulkanBackend::find_surface(void* surface) {
    const auto it = surfaces_.find(surface);
    return it != surfaces_.end() ? it->second.get() : nullptr;
}

bool VulkanBackend::has_surface(void* surface) const {
    return surfaces_.contains(surface);
}

bool VulkanBackend::initialize() {
    if (initialized_) {
        return true;
    }

    if (window_ == nullptr) {
        CFW_LOG_ERROR("VulkanBackend: initialize failed, window is null");
        return false;
    }

    void* native_handle = nullptr;
#if defined(_WIN32)
    native_handle = SDL_GetPointerProperty(
        SDL_GetWindowProperties(window_),
        SDL_PROP_WINDOW_WIN32_HWND_POINTER,
        nullptr);
#elif defined(__APPLE__)
    native_handle = SDL_GetPointerProperty(
        SDL_GetWindowProperties(window_),
        SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
        nullptr);
#elif defined(__linux__)
    const SDL_WindowID x11_window = static_cast<SDL_WindowID>(SDL_GetNumberProperty(
        SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    if (x11_window != 0) {
        native_handle = reinterpret_cast<void*>(static_cast<uintptr_t>(x11_window));
    }
#endif

    if (native_handle == nullptr) {
        CFW_LOG_ERROR("VulkanBackend: failed to get native window handle from SDL");
        return false;
    }

    surface_ = native_handle;
    Corona::set_default_surface(surface_);
    Corona::DisplaySurfaceCommand surface_command{};
    surface_command.kind = Corona::DisplaySurfaceCommand::Kind::Changed;
    surface_command.surface = surface_;
    Corona::DisplaySurfaceCommandChannel::instance().commands().push(std::move(surface_command));

    // Register the main window's surface (allocates its image handle, creates initial RT).
    if (!register_surface(surface_, window_)) {
        CFW_LOG_ERROR("VulkanBackend: failed to register main surface");
        return false;
    }

    initialized_ = true;
    CFW_LOG_INFO("VulkanBackend: initialized");
    return true;
}

void VulkanBackend::shutdown() {
    if (!initialized_) {
        return;
    }

    // Release every surface's image handle and GPU resources.
    for (auto& [surface, render] : surfaces_) {
        if (render && render->image_handle != 0) {
            render->published_image.retire().wait();
            if (auto image = Corona::SharedDataHub::instance().image_write(render->image_handle)) {
                if (image->consumed_receipt.serial != 0) {
                    render->resources.executor.wait_idle(image->consumed_receipt);
                }
                if (image->submit_receipt.serial != 0) {
                    render->resources.executor.wait_idle(image->submit_receipt);
                }
                *image = ImageDevice{};
            }
            if (render->resources.last_receipt.serial != 0) {
                render->resources.executor.wait_idle(render->resources.last_receipt);
            }
            // 命令没被接受（DAG 已停机 / 队列拒绝）时不能装作销毁成功：句柄一旦清零，
            // 这个图像实体和它的 GPU 资源就再也找不回来了 —— 至少把句柄写进日志。
            if (!Corona::Ecs::request_destroy_image(render->image_handle)) {
                CFW_LOG_WARNING(
                    "VulkanBackend: image {} could not be queued for destruction during "
                    "shutdown; the entity is orphaned with the world",
                    render->image_handle);
            }
            render->image_handle = 0;
        }
    }
    surfaces_.clear();

    pipeline_ready_ = false;
    pipeline_.reset();
    rebuild_needed_ = false;
    surface_ = nullptr;

    initialized_ = false;
    CFW_LOG_INFO("VulkanBackend: shutdown");
}

bool VulkanBackend::register_surface(void* surface, SDL_Window* window) {
    if (surface == nullptr) {
        return false;
    }
    if (surfaces_.contains(surface)) {
        return true;  // idempotent
    }

    auto render = std::make_unique<PerSurfaceRender>();
    // 结构创建走 tick 边界命令通道（ECS 单写者，P1）。装配期（引擎初始化、系统线程
    // 还没开始）由本线程直接应用；运行期由 DAG 在边界创建并结算。
    render->image_handle = Corona::Ecs::request_create_image(Corona::Ecs::CreateImagePayload{});
    if (render->image_handle == 0) {
        CFW_LOG_ERROR("VulkanBackend: failed to create the image entity for surface {}", surface);
        return false;
    }
    render->published_image = Detail::PublishedImage(render->image_handle);
    if (auto image_device =
            Corona::SharedDataHub::instance().image_write(render->image_handle)) {
        *image_device = ImageDevice{};
    } else {
        CFW_LOG_ERROR("VulkanBackend: failed to acquire image storage handle for surface {}", surface);
        Corona::Ecs::request_destroy_image(render->image_handle);
        return false;
    }

    // Best-effort initial render target from the window's current pixel size.
    if (window != nullptr) {
        int w = 0;
        int h = 0;
        if (SDL_GetWindowSizeInPixels(window, &w, &h) && w > 0 && h > 0) {
            ensure_render_target(render->resources, static_cast<uint32_t>(w),
                                 static_cast<uint32_t>(h), kUiRenderTargetUsage);
        }
    }

    surfaces_.emplace(surface, std::move(render));
    CFW_LOG_INFO("VulkanBackend: registered surface {}", surface);
    return true;
}

void VulkanBackend::unregister_surface(void* surface) {
    auto it = surfaces_.find(surface);
    if (it == surfaces_.end()) {
        return;
    }

    // Drain both Display's consumed receipt and our producer executor before releasing the
    // image handle. This is the same producer/consumer ordering used by resize/rebuild.
    auto& render = *it->second;
    render.published_image.retire().wait();
    if (render.image_handle != 0) {
        if (auto image = Corona::SharedDataHub::instance().image_write(render.image_handle)) {
            if (image->consumed_receipt.serial != 0) {
                render.resources.executor.wait_idle(image->consumed_receipt);
            }
            if (image->submit_receipt.serial != 0) {
                render.resources.executor.wait_idle(image->submit_receipt);
            }
            *image = ImageDevice{};
        }
    }
    if (render.resources.last_receipt.serial != 0) {
        render.resources.executor.wait_idle(render.resources.last_receipt);
    }

    if (render.image_handle != 0) {
        // 同上：命令没被接受时把句柄写进日志，别让它悄悄消失。
        if (!Corona::Ecs::request_destroy_image(render.image_handle)) {
            CFW_LOG_WARNING(
                "VulkanBackend: image {} could not be queued for destruction while "
                "unregistering surface {}; the entity is orphaned with the world",
                render.image_handle, surface);
        }
        render.image_handle = 0;
    }
    surfaces_.erase(it);
    CFW_LOG_INFO("VulkanBackend: unregistered surface {}", surface);
}

void VulkanBackend::new_frame(void* surface) {
    if (!initialized_) {
        return;
    }
    auto* render = find_surface(surface);
    if (render == nullptr || render->image_handle == 0) {
        return;
    }

    // GPU sync: wait for Display to finish consuming our image before we render new content.
    if (auto image_device =
            Corona::SharedDataHub::instance().image_write(render->image_handle)) {
        // The first frame has no Display submission to wait for yet.
        if (image_device->consumed_receipt.serial != 0) {
            render->resources.executor.wait(image_device->consumed_receipt);
        }
    }
}

bool VulkanBackend::ensure_pipeline() {
    if (pipeline_ready_) {
        return true;
    }

    using Raster = ::RasterPipeline<>;
    using Format = Raster::VertexFormat;
    Raster::RuntimeShader shader;
    const auto& vertex = ocarina::shader_library::ui_quad_vert_slang;
    const auto& fragment = ocarina::shader_library::ui_quad_frag_slang;
    shader.vertex.assign(vertex.begin(), vertex.end());
    shader.fragment.assign(fragment.begin(), fragment.end());
    shader.uniformBytes = sizeof(Gpu::Stages::DrawUniforms);
    shader.vertexStride = sizeof(UI::DrawVertex);
    shader.vertexAttributes = {{0, offsetof(UI::DrawVertex, pos), Format::Float2},
                               {1, offsetof(UI::DrawVertex, uv), Format::Float2},
                               {2, offsetof(UI::DrawVertex, color), Format::Float4}};
    pipeline_.emplace(std::move(shader), Raster::State{
        .depthWrite = false, .blend = Raster::Blend::Alpha, .depthTest = false});
    pipeline_ready_ = true;
    return pipeline_ready_;
}

void VulkanBackend::render_quads(void* surface, std::span<const QuadDraw> quads,
                                 uint32_t target_pixels_w, uint32_t target_pixels_h) {
    if (!initialized_) {
        return;
    }
    auto* render = find_surface(surface);
    if (render == nullptr) {
        return;
    }
    if (!ensure_pipeline()) {
        return;
    }

    uint32_t tw = target_pixels_w;
    uint32_t th = target_pixels_h;
    if (tw == 0 || th == 0) {
        tw = render->resources.width;
        th = render->resources.height;
    }
    if (tw == 0 || th == 0) {
        return;
    }

    if (compositor_.composite(quads, render->resources, *pipeline_, tw, th, kUiRenderTargetUsage)) {
        render->resources.frame_ready = true;
    }
}

bool VulkanBackend::initialize_imgui_renderer() {
    return ensure_pipeline() && imgui_renderer_.initialize();
}

void VulkanBackend::shutdown_imgui_renderer() {
    for (auto& [surface, render] : surfaces_) {
        if (render->resources.last_receipt.serial)
            render->resources.executor.wait_completed(render->resources.last_receipt);
    }
    imgui_renderer_.shutdown();
}

void VulkanBackend::render_imgui(void* surface, const ImDrawData& data, uint32_t width, uint32_t height) {
    auto* render = find_surface(surface);
    if (!initialized_ || !render || !ensure_pipeline() || width == 0 || height == 0) return;
    if (render->resources.width != width || render->resources.height != height) rebuild(surface, width, height);
    new_frame(surface);
    if (imgui_renderer_.render(data, render->resources, *pipeline_, width, height))
        render->resources.frame_ready = true;
}

void VulkanBackend::present_surface(void* surface) {
    if (!initialized_) {
        return;
    }
    auto* render = find_surface(surface);
    if (render == nullptr || !render->resources.frame_ready ||
        !render->resources.render_target || render->image_handle == 0) {
        return;
    }

    if (auto image_device =
            Corona::SharedDataHub::instance().image_write(render->image_handle)) {
        const auto submit_receipt = render->resources.last_receipt;
        if (submit_receipt.serial == 0) {
            CFW_LOG_WARNING(
                "VulkanBackend: publishing UI frame with empty submit receipt "
                "(surface={}, image_handle={}, frame={}, extent={}x{})",
                surface,
                render->image_handle,
                render->frame_index,
                render->resources.width,
                render->resources.height);
        }
        image_device->image = render->resources.render_target;
        image_device->submit_receipt = submit_receipt;
        image_device->metadata = {++render->frame_index,
                                  render->resources.width,
                                  render->resources.height};
    } else {
        return;
    }

    // Only the main window drives the default-surface camera size.
    if (surface == surface_) {
        sync_default_surface_camera_size(surface, render->resources.width, render->resources.height);
    }

    Corona::UIFrameCommand frame{surface,
                                 render->image_handle,
                                 render->frame_index,
                                 render->resources.width,
                                 render->resources.height};
    if (!render->first_present_published) {
        frame.first_present_ticket = render->first_present_ticket;
        render->first_present_published = true;
    }
    frame.published_image = render->published_image;
    Corona::push_ui_frame(frame);

    render->resources.frame_ready = false;
}

void VulkanBackend::rebuild(void* surface, uint32_t pixel_w, uint32_t pixel_h) {
    if (!initialized_ || pixel_w == 0 || pixel_h == 0) {
        return;
    }
    auto* render = find_surface(surface);
    if (render == nullptr) {
        return;
    }

    const bool size_changed = !render->resources.render_target ||
                              render->resources.width != pixel_w ||
                              render->resources.height != pixel_h;
    if (size_changed) {
        // One INFO line per render-target recreation. Resizes are rare (one per size change, not per
        // frame) and this is the path where engine shutdowns reporting "Vulkan device lost during
        // compose/present" have been observed, so the log right before a loss should say whether
        // recreations were happening. Note the drains below cover the *UI* executor only; the loss is
        // detected in display_system's compose/present, which may sit on a different queue.
        CFW_LOG_INFO("VulkanBackend: rebuilding surface={} {}x{} -> {}x{} image_handle={} last_receipt={}",
                     surface,
                     render->resources.width,
                     render->resources.height,
                     pixel_w,
                     pixel_h,
                     render->image_handle,
                     render->resources.last_receipt.serial);
        if (render->image_handle != 0) {
            if (auto image_device =
                    Corona::SharedDataHub::instance().image_write(render->image_handle)) {
                if (image_device->consumed_receipt.serial != 0) {
                    render->resources.executor.wait_idle(image_device->consumed_receipt);
                }
            }
        }
        if (render->resources.last_receipt.serial != 0) {
            render->resources.executor.wait_idle(render->resources.last_receipt);
        }
    }

    if (!ensure_render_target(render->resources, pixel_w, pixel_h, kUiRenderTargetUsage)) {
        if (surface == surface_) {
            rebuild_needed_ = true;
        }
        return;
    }

    if (surface == surface_) {
        sync_default_surface_camera_size(surface, pixel_w, pixel_h);
        rebuild_needed_ = false;
    }
}

uint32_t VulkanBackend::surface_width(void* surface) const {
    const auto it = surfaces_.find(surface);
    return it != surfaces_.end() ? it->second->resources.width : 0;
}

uint32_t VulkanBackend::surface_height(void* surface) const {
    const auto it = surfaces_.find(surface);
    return it != surfaces_.end() ? it->second->resources.height : 0;
}

bool VulkanBackend::ensure_render_target(ViewportRenderResources& resources, uint32_t width, uint32_t height,
                                         HardwareImage::Usage usage) {
    if (width == 0 || height == 0) {
        return false;
    }

    if (resources.render_target && resources.width == width && resources.height == height) {
        return true;
    }

    // SRGBA8_UNORM does not support VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT on many GPUs.
    // When the render target is used as a storage image, use a storage-capable format
    // (RGBA16_FLOAT) to avoid VK_ERROR_FORMAT_NOT_SUPPORTED.
    const bool storage = usage == HardwareImage::Usage::StorageImage || usage == HardwareImage::Usage::SampledStorageImage;
    const auto target_format = storage ? HardwareImage::Format::RGBA16_FLOAT : HardwareImage::Format::RGBA8_SRGB;

    HardwareImage new_target(width, height, target_format, usage);
    if (!new_target) {
        CFW_LOG_ERROR("VulkanBackend: create render target failed ({}x{})", width, height);
        return false;
    }
    new_target.setClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    resources.render_target = std::move(new_target);
    resources.width = width;
    resources.height = height;
    resources.frame_ready = false;

    return true;
}

}  // namespace Corona::Systems
