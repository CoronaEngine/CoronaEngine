#pragma once

#include "cpu_ui_frame.h"
#include "image/image_source.h"

#include <mutex>
#include <optional>
#include <utility>

namespace Corona {

namespace CpuFrameDetail {
// One latest snapshot per view. Only the active reader can consume it.
struct CpuFrameSlot {
    explicit CpuFrameSlot(UiViewId id) : view(id) {}

    const UiViewId view;
    std::mutex mutex;
    CpuFrameRef latest;
    std::uint64_t sequence = 0;
    bool bound = false;
    bool closed = false;
};
}  // namespace CpuFrameDetail

// A move-only lease. Transfer it to the consuming thread before use. The
// reader has no dependency on the service, browser or window lifetime.
class CpuFrameReader {
   public:
    CpuFrameReader() = default;
    CpuFrameReader(CpuFrameReader&&) noexcept = default;
    CpuFrameReader& operator=(CpuFrameReader&& other) noexcept {
        if (this != &other) {
            reset();
            slot_ = std::move(other.slot_);
        }
        return *this;
    }
    ~CpuFrameReader() { reset(); }

    [[nodiscard]] UiViewId view() const { return slot_ ? slot_->view : UiViewId{}; }
    [[nodiscard]] bool closed() const {
        if (!slot_) return true;
        std::lock_guard lock(slot_->mutex);
        return slot_->closed;
    }
    explicit operator bool() const { return !closed(); }

    // A scheduling hint only. A newer snapshot may replace this one before take.
    [[nodiscard]] std::optional<CpuFrameInfo> peek_latest() const {
        if (!slot_) return {};
        std::lock_guard lock(slot_->mutex);
        if (!slot_->latest) return {};
        const auto& frame = *slot_->latest;
        return CpuFrameInfo{frame.view, frame.sequence, frame.width, frame.height};
    }
    [[nodiscard]] CpuFrameRef take_latest() {
        if (!slot_) return {};
        std::lock_guard lock(slot_->mutex);
        return std::move(slot_->latest);
    }
    void reset() {
        if (auto slot = std::move(slot_)) {
            std::lock_guard lock(slot->mutex);
            slot->bound = false;
        }
    }

   private:
    friend class CpuFrameMailbox;
    friend class ImageReader;
    static CpuFrameReader claim(std::shared_ptr<CpuFrameDetail::CpuFrameSlot> slot) {
        if (!slot) return {};
        std::lock_guard lock(slot->mutex);
        if (!slot->view || slot->closed || slot->bound) return {};
        slot->bound = true;
        return CpuFrameReader(std::move(slot));
    }
    explicit CpuFrameReader(std::shared_ptr<CpuFrameDetail::CpuFrameSlot> slot) : slot_(std::move(slot)) {}
    std::shared_ptr<CpuFrameDetail::CpuFrameSlot> slot_;
};

class CpuFrameMailbox {
   public:
    explicit CpuFrameMailbox(UiViewId view) : slot_(std::make_shared<CpuFrameDetail::CpuFrameSlot>(view)) {}
    CpuFrameMailbox(const CpuFrameMailbox&) = delete;
    CpuFrameMailbox& operator=(const CpuFrameMailbox&) = delete;
    ~CpuFrameMailbox() { close(); }

    [[nodiscard]] ImageSource source() const { return ImageSource(slot_); }
    [[nodiscard]] CpuFrameReader acquire_reader() { return CpuFrameReader::claim(slot_); }

    // Standalone clients can consume the same slot only while it is unbound.
    [[nodiscard]] CpuFrameRef take_unbound() {
        std::lock_guard lock(slot_->mutex);
        return slot_->bound ? CpuFrameRef{} : std::move(slot_->latest);
    }

    [[nodiscard]] bool publish(CpuFrameRef frame) {
        if (!frame || frame->view != slot_->view || !frame->valid()) return false;
        std::lock_guard lock(slot_->mutex);
        if (slot_->closed || frame->sequence <= slot_->sequence) return false;
        slot_->sequence = frame->sequence;
        slot_->latest.swap(frame);
        return true;
    }

    // Release the pending snapshot when the producer runs out of paint leases.
    void discard_latest() { clear(false); }
    void close() { clear(true); }

   private:
    void clear(bool close) {
        CpuFrameRef retired;
        std::lock_guard lock(slot_->mutex);
        slot_->closed |= close;
        retired = std::move(slot_->latest);
    }
    const std::shared_ptr<CpuFrameDetail::CpuFrameSlot> slot_;
};

}  // namespace Corona
