#pragma once

#include <vulkan/vulkan_core.h>

struct HardwareDisplayer;

namespace Corona::Systems::DisplayDetail {

struct PresentationSurface {
    VkSurfaceFormatKHR format{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    VkExtent2D extent{};
};

[[nodiscard]] bool presentation_surface_encodes_srgb(VkFormat format) noexcept;
[[nodiscard]] PresentationSurface query_presentation_surface(void* native_window, HardwareDisplayer& displayer);

// SDL exposes NSWindow on Cocoa; Horizon consumes its NSView.
// Native surface identities held by Engine remain unchanged.
[[nodiscard]] void* horizon_native_window(void* native_window);

}  // namespace Corona::Systems::DisplayDetail
