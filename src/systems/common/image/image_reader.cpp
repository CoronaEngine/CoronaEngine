#include "image_reader.h"
#include <systems/common/cpu_frame_mailbox.h>
#include <diagnostics/ui_frame_trace.h>
#include <stdexcept>

namespace Corona {

struct ImageReadState {
    std::shared_ptr<Systems::Detail::PublishedImageSlot> gpu;
    CpuFrameReader cpu;
    CpuFrameRef pending;
    HardwareImage texture;
    Systems::Detail::ImageFrameMetadata metadata{};
    Gpu::Submission upload, last_read;
    ImageReceipt stats;
    std::uint64_t last_submission{}, invalid_submission{};

    ~ImageReadState() {
        if (gpu) gpu->claimed = false;
    }

    void update_texture(Gpu::Queue& queue) {
        if (auto next = cpu.take_latest()) {
            stats.last = {next->sequence, static_cast<std::uint32_t>(next->width),
                          static_cast<std::uint32_t>(next->height)};
            stats.consumer = std::this_thread::get_id();
            ++stats.count;
            stats.bytes += next->bgra.size();
            Diagnostics::trace_ui_frame("dag_receive", next->view, next->sequence, next->width, next->height);
            pending = std::move(next);
        }
        if (!pending) return;
        const auto& frame = *pending;
        const auto width = static_cast<std::uint32_t>(frame.width);
        const auto height = static_cast<std::uint32_t>(frame.height);
        Gpu::Audit::Scope audit{"Display", "image_upload"};
        auto target = texture;
        if (!target || metadata.width != width || metadata.height != height) {
            target = HardwareImage(width, height, HardwareImage::Format::RGBA8_UNORM,
                                   HardwareImage::Usage::SampledImage);
            if (!target) throw std::runtime_error("Image texture allocation failed");
        } else {
            // A previous upload may have succeeded without a subsequent read.
            queue.wait(last_read.serial ? last_read : upload);
        }
        // copyFrom stages the bytes synchronously. Keep pending on failure.
        upload = queue.stream() << target.copyFrom(frame.bgra.data()) << Gpu::commit();
        texture = std::move(target);
        last_read = {};
        metadata = {frame.sequence, width, height, 0, 0, 0, 0,
                    {ImageFormat::Bgra8Unorm, ImageTransfer::SRGB, ImageAlpha::Premultiplied}};
        Gpu::Audit::record_upload(frame.bgra.size());
        Diagnostics::trace_ui_frame("dag_upload", frame.view, frame.sequence, frame.width, frame.height);
        stats.uploaded = frame.sequence;
        ++stats.uploads;
        pending.reset();
    }
};

ImageReader::ImageReader(const ImageSource& source) {
    auto state = std::make_shared<ImageReadState>();
    if (const auto* cpu = std::get_if<ImageSource::Cpu>(&source.slot_)) {
        state->cpu = CpuFrameReader::claim(cpu->lock());
        if (!state->cpu) return;
    } else if (const auto* gpu = std::get_if<ImageSource::Gpu>(&source.slot_)) {
        auto slot = gpu->lock();
        if (!slot || slot->retired || slot->claimed.exchange(true)) return;
        state->gpu = std::move(slot);
    } else {
        return;
    }
    state_ = std::move(state);
}

bool ImageReader::closed() const {
    return !state_ || (state_->gpu ? state_->gpu->retired.load() : state_->cpu.closed());
}

std::optional<ImageLease> ImageReader::acquire(Gpu::Queue& queue) {
    if (closed()) return {};
    // The only possible second owner is the previous lease. Reject reentry
    // before it can deadlock on the same non-recursive ECS slot lock.
    if (state_.use_count() != 1) throw std::logic_error("Image is already acquired");
    if (!state_->gpu) {
        state_->update_texture(queue);
        if (!state_->texture || state_->cpu.closed()) return {};
        return ImageLease(state_);
    }
    Systems::Detail::PublishedImage publication;
    publication.state_ = state_->gpu;
    auto access = publication.acquire_write(SharedDataHub::instance());
    if (!access || !access->images()) return {};
    const auto& slot = *access->images();
    if (slot.submit_receipt.serial == state_->invalid_submission ||
        !slot.image || !slot.submit_receipt.serial || !slot.metadata.frame_index ||
        !slot.metadata.width || !slot.metadata.height) return {};
    auto& stats = state_->stats;
    if (slot.submit_receipt.serial != state_->last_submission) {
        state_->last_submission = slot.submit_receipt.serial;
        ++stats.count;
        stats.consumer = std::this_thread::get_id();
        stats.last = {slot.metadata.frame_index, slot.metadata.width, slot.metadata.height};
    }
    return ImageLease(state_, std::move(access));
}

void ImageReader::invalidate() {
    if (closed()) return;
    if (state_.use_count() != 1) throw std::logic_error("Cannot invalidate a leased image");
    if (!state_->gpu) {
        (void)state_->cpu.take_latest();
        state_->pending.reset();
        state_->texture = {};
        return;
    }
    Systems::Detail::PublishedImage publication;
    publication.state_ = state_->gpu;
    auto access = publication.acquire_write(SharedDataHub::instance());
    if (access && access->images()) state_->invalid_submission = access->images()->submit_receipt.serial;
}

ImageReceipt ImageReader::receipt() const {
    return state_ ? state_->stats : ImageReceipt{};
}

void ImageReader::presented(std::uint64_t version) {
    if (!state_) return;
    auto& stats = state_->stats;
    stats.presented = version;
    ++stats.presents;
    if (!state_->gpu)
        Diagnostics::trace_ui_frame("present", state_->cpu.view(), version, stats.last.width, stats.last.height);
}

const HardwareImage& ImageLease::image() const {
    return access_ ? access_->images()->image : owner_->texture;
}

const Systems::Detail::ImageFrameMetadata& ImageLease::metadata() const {
    return access_ ? access_->images()->metadata : owner_->metadata;
}

const Gpu::Submission& ImageLease::ready() const {
    return access_ ? access_->images()->submit_receipt : owner_->upload;
}

void ImageLease::consumed(const Gpu::Submission& read) {
    if (!owner_) return;
    if (read.serial) {
        if (access_) access_->images()->consumed_receipt = read;
        else owner_->last_read = read;
    }
    access_.reset();
    owner_.reset();
}

}  // namespace Corona
