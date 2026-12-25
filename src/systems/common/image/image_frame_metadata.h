#pragma once

#include <cstdint>

namespace Corona {

enum class ImageFormat : std::uint8_t { Rgba16Float, Rgba8Unorm, Bgra8Unorm };
enum class ImageTransfer : std::uint8_t { SRGB, Linear };
enum class ImageAlpha : std::uint8_t { Opaque, Straight, Premultiplied };

struct ImageDescription {
    ImageFormat format{ImageFormat::Rgba16Float};
    ImageTransfer transfer{ImageTransfer::SRGB};
    ImageAlpha alpha{ImageAlpha::Opaque};
    bool operator==(const ImageDescription&) const = default;

    // Bit assignments shared with composite.comp.glsl. The upload preserves
    // byte order in an RGBA view, so any swizzle happens exactly once.
    [[nodiscard]] constexpr std::uint32_t sample_flags() const noexcept {
        return (format == ImageFormat::Bgra8Unorm ? 1u : 0u) |
               (alpha == ImageAlpha::Premultiplied ? 2u : 0u) |
               (alpha == ImageAlpha::Straight ? 4u : 0u) |
               (transfer == ImageTransfer::Linear ? 8u : 0u);
    }
};

namespace Systems::Detail {

/** Metadata published under the same storage lock as its image and submit receipt. */
struct ImageFrameMetadata {
    uint64_t frame_index = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t viewport_x = 0;
    uint32_t viewport_y = 0;
    uint32_t viewport_width = 0;
    uint32_t viewport_height = 0;
    ImageDescription description{};
    bool operator==(const ImageFrameMetadata&) const = default;
};

}  // namespace Systems::Detail
}  // namespace Corona
