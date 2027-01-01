#pragma once

#include <memory>
#include <type_traits>
#include <utility>
#include <variant>

namespace Corona {
namespace CpuFrameDetail { struct CpuFrameSlot; }
namespace Systems::Detail { struct PublishedImageSlot; }
class ImageReader;
namespace Systems::Detail { class PublishedImage; }

// Safe to copy through a control event. No GPU headers, owning references,
// snapshot or exclusive reader cross the publication boundary.
class ImageSource {
   public:
    ImageSource() = default;
    static ImageSource from_cpu(std::weak_ptr<CpuFrameDetail::CpuFrameSlot> slot) {
        return slot.expired() ? ImageSource{} : ImageSource(std::move(slot));
    }
    explicit operator bool() const noexcept { return slot_.index() != 0; }

    [[nodiscard]] bool same_source(const ImageSource& other) const noexcept {
        return std::visit([&](const auto& slot) {
            using Slot = std::decay_t<decltype(slot)>;
            const auto* rhs = std::get_if<Slot>(&other.slot_);
            if constexpr (std::is_same_v<Slot, std::monostate>) return rhs != nullptr;
            else return rhs && !slot.owner_before(*rhs) && !rhs->owner_before(slot);
        }, slot_);
    }

   private:
    friend class Systems::Detail::PublishedImage;
    friend class ImageReader;
    using Cpu = std::weak_ptr<CpuFrameDetail::CpuFrameSlot>;
    using Gpu = std::weak_ptr<Systems::Detail::PublishedImageSlot>;
    explicit ImageSource(Cpu slot) : slot_(std::move(slot)) {}
    explicit ImageSource(Gpu slot) : slot_(std::move(slot)) {}
    std::variant<std::monostate, Cpu, Gpu> slot_;
};

}  // namespace Corona
