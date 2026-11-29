#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#elif defined(__APPLE__)
#define VK_USE_PLATFORM_METAL_EXT
#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#endif

#include "presentation_surface.h"
#include <corona/gpu.h>


#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace Corona::Systems::DisplayDetail {
namespace {

VkExtent2D drawable_extent(void* native_window) {
#if defined(_WIN32)
    const auto window = static_cast<HWND>(native_window);
    RECT rect{};
    if (!IsWindow(window) || !IsWindowVisible(window) || IsIconic(window) ||
        !GetClientRect(window, &rect) || rect.right <= rect.left || rect.bottom <= rect.top) {
        return {};
    }
    return {static_cast<uint32_t>(rect.right - rect.left), static_cast<uint32_t>(rect.bottom - rect.top)};
#elif defined(__APPLE__)
    NSView* view = static_cast<NSView*>(native_window);
    if (!view.window || !view.window.visible || view.window.miniaturized) return {};
    const CGSize size = [view convertSizeToBacking:view.bounds.size];
    if (size.width <= 0 || size.height <= 0) return {};
    return {static_cast<uint32_t>(size.width), static_cast<uint32_t>(size.height)};
#else
    (void)native_window;
    throw std::runtime_error("Presentation surfaces require a Win32 or Cocoa native window");
#endif
}

}  // namespace

bool presentation_surface_encodes_srgb(VkFormat format) noexcept {
    switch (format) {
        case VK_FORMAT_R8_SRGB:
        case VK_FORMAT_R8G8_SRGB:
        case VK_FORMAT_R8G8B8_SRGB:
        case VK_FORMAT_B8G8R8_SRGB:
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_SRGB:
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
            return true;
        default:
            return false;
    }
}

void* horizon_native_window(void* native_window) {
    if (!native_window) throw std::runtime_error("Presentation native window is null");
#if defined(__APPLE__)
    id object = static_cast<id>(native_window);
    if ([object isKindOfClass:[NSWindow class]]) {
        NSWindow* window = static_cast<NSWindow*>(object);
        return window.contentView;
    }
    if (![object isKindOfClass:[NSView class]]) throw std::runtime_error("Presentation requires NSWindow or NSView");
#endif
    return native_window;
}

PresentationSurface query_presentation_surface(void* native_window, HardwareDisplayer& displayer) {
    native_window = horizon_native_window(native_window);
    PresentationSurface result;
    result.extent = drawable_extent(native_window);
    if (result.extent.width == 0 || result.extent.height == 0) return result;

    result.format.format = static_cast<VkFormat>(displayer.vulkanSurfaceFormat());
    if (result.format.format == VK_FORMAT_UNDEFINED) result.extent = {};
    return result;
}

}  // namespace Corona::Systems::DisplayDetail
