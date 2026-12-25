#pragma once

#include <systems/common/cpu_frame_mailbox.h>

#include <thread>

namespace Corona::Systems::Detail {

// Separate CPU receipt, successful transfer and actual WSI presentation.
// A skipped present must not consume the only update for a static document.
struct CpuFrameReceipt {
    CpuFrameInfo last{};
    std::uint64_t count = 0;
    std::uint64_t bytes = 0;
    std::thread::id consumer;
    std::uint64_t uploaded = 0;
    std::uint64_t presented = 0;
    std::uint64_t uploads = 0;
    std::uint64_t presents = 0;
};

// A binding owns one exclusive reader. Window lifetime and revision checks
// happen in WindowBindings before replacing a reader.
class CpuSurfaceInput {
   public:
    [[nodiscard]] bool bind(CpuFrameReader reader) {
        if (!reader) return false;
        reader_ = std::move(reader);
        receipt_ = {};
        return true;
    }
    [[nodiscard]] UiViewId view() const { return reader_ ? reader_.view() : UiViewId{}; }
    [[nodiscard]] bool has_frame() const { return reader_.peek_latest().has_value(); }
    void uploaded(std::uint64_t sequence) {
        receipt_.uploaded = sequence;
        ++receipt_.uploads;
    }
    void presented(std::uint64_t sequence) {
        receipt_.presented = sequence;
        ++receipt_.presents;
    }
    [[nodiscard]] CpuFrameRef take_latest() {
        auto frame = reader_.take_latest();
        if (!frame) return {};
        receipt_.last = {frame->view, frame->sequence, frame->width, frame->height};
        ++receipt_.count;
        receipt_.bytes += frame->bgra.size();
        receipt_.consumer = std::this_thread::get_id();
        return frame;
    }
    [[nodiscard]] CpuFrameReceipt receipt() const { return receipt_; }
    void retire() {
        reader_.reset();
        receipt_ = {};
    }

   private:
    CpuFrameReader reader_;
    CpuFrameReceipt receipt_;
};

}  // namespace Corona::Systems::Detail
