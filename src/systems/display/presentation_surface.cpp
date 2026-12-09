#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#elif defined(__APPLE__)
#define VK_USE_PLATFORM_METAL_EXT
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#endif

#include "presentation_surface.h"
#include <Horizon.h>

#if defined(__linux__)
#include <X11/Xlib.h>
#endif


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
#elif defined(__linux__)
    // X11: the handle is the window id. Ask the server for the current geometry of
    // that window; a mapped, non-zero-sized window is the Linux analogue of the
    // Win32 "visible and not minimised" test above.
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) return {};
    const Window window = static_cast<Window>(reinterpret_cast<uintptr_t>(native_window));
    XWindowAttributes attributes{};
    const bool valid = XGetWindowAttributes(display, window, &attributes) != 0 &&
                       attributes.map_state == IsViewable &&
                       attributes.width > 0 && attributes.height > 0;
    const int width = attributes.width;
    const int height = attributes.height;
    XCloseDisplay(display);
    if (!valid) return {};
    return {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
#else
    (void)native_window;
    throw std::runtime_error("Presentation surfaces require a Win32, Cocoa or X11 native window");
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
    NSView* view = nil;
    if ([object isKindOfClass:[NSWindow class]]) {
        view = static_cast<NSWindow*>(object).contentView;
    } else if ([object isKindOfClass:[NSView class]]) {
        view = static_cast<NSView*>(object);
    } else {
        throw std::runtime_error("Presentation requires NSWindow or NSView");
    }

    // Vulkan presents through a CAMetalLayer. SDL only attaches one to the content
    // view when the window is created with SDL_WINDOW_METAL, which this host does
    // not do, and a layer whose drawableSize is still 0x0 makes every present
    // invisible -- the window then stays at its default (white) background. Create
    // the layer here, before Horizon's surface creation reuses it, and keep the
    // drawable size in sync with the view as it resizes.
    CAMetalLayer* layer = static_cast<CAMetalLayer*>(view.layer);
    if (![layer isKindOfClass:[CAMetalLayer class]]) {
        layer = [CAMetalLayer layer];
        layer.device = MTLCreateSystemDefaultDevice();
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        [view setWantsLayer:YES];
        [view setLayer:layer];
    }
    const CGSize backing = [view convertSizeToBacking:view.bounds.size];
    if (backing.width > 0 && backing.height > 0 &&
        (layer.drawableSize.width != backing.width ||
         layer.drawableSize.height != backing.height)) {
        layer.drawableSize = backing;
    }
    return view;
#else
    return native_window;
#endif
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
