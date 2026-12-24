#pragma once

#include <core/gpu.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace Corona::Systems::UI {

using UiTextureId = std::uint64_t;
inline constexpr UiTextureId k_invalid_texture_id = 0;
constexpr bool is_valid_texture_id(UiTextureId id) { return id != k_invalid_texture_id; }

// UI-thread only. Each sampled image has a chain of GPU uses: upload, reads
// from one or more viewport queues, next upload. Releasing an ID prevents
// subsequent lookup while a draw being recorded can still publish its receipt.
class UiTextureRegistry {
   public:
    static UiTextureRegistry& instance();
    UiTextureRegistry(const UiTextureRegistry&) = delete;
    UiTextureRegistry& operator=(const UiTextureRegistry&) = delete;

    // Register an existing sampled image. Its producer must keep its contents
    // stable while registered. Only images allocated by create() accept update().
    [[nodiscard]] UiTextureId register_texture(HardwareImage image, Gpu::Submission ready = {});
    [[nodiscard]] UiTextureId create(int width, int height);

    // A matching resize replaces the ID only once the new pixels are uploaded.
    // On false the caller can request a fresh frame and keep drawing the old one.
    [[nodiscard]] bool update(UiTextureId& id, int requested_width, int requested_height,
                              int paint_width, int paint_height, std::span<const std::uint8_t> bgra);

    class Texture {
       public:
        [[nodiscard]] const HardwareImage& image() const { return image_; }
        [[nodiscard]] const Gpu::Submission& last_use() const { return last_use_; }
        void mark_sampled(const Gpu::Submission& receipt) { last_use_ = receipt; }

       private:
        friend class UiTextureRegistry;
        HardwareImage image_;
        Gpu::Submission last_use_;
        int width_ = 0, height_ = 0;  // Zero for externally supplied images.
    };
    using Lease = std::shared_ptr<Texture>;
    [[nodiscard]] Lease acquire(UiTextureId id) const;

    void release(UiTextureId id);
    void collect();
    void shutdown();

   private:
    UiTextureRegistry() = default;
    UiTextureId insert(Lease texture);
    UiTextureId upload_new(int width, int height, std::span<const std::uint8_t> bgra);

    UiTextureId next_id_ = 1;  // Odd IDs, independent of the renderer's font atlas (2).
    std::unordered_map<UiTextureId, Lease> textures_;
    Gpu::Queue uploads_;
    // Delay the CPU-side completion check to avoid stalling on a recent draw.
    // The receipt (not the number of frames) determines when releasing is safe.
    std::array<std::vector<Lease>, 3> retired_;
    std::size_t retirement_slot_ = 0;
};

}  // namespace Corona::Systems::UI
