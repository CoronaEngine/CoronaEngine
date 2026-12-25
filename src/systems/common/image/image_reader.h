#pragma once

#include "image_source.h"
#include "published_image.h"
#include <cstdint>
#include <thread>

namespace Corona {

struct ImageReceipt {
    struct Frame {
        std::uint64_t sequence{};
        std::uint32_t width{}, height{};
    };
    Frame last{};
    std::uint64_t binding_revision{};
    std::uint64_t count{}, bytes{};
    std::thread::id consumer;
    std::uint64_t uploaded{}, presented{}, uploads{}, presents{};
};

struct ImageReadState;

// A lease is valid only during one DAG composition. Dropping it on a cache
// hit or exception releases all access without inventing a read submission.
class ImageLease {
   public:
    ImageLease(ImageLease&&) noexcept = default;
    ImageLease(const ImageLease&) = delete;
    [[nodiscard]] const HardwareImage& image() const;
    [[nodiscard]] const Systems::Detail::ImageFrameMetadata& metadata() const;
    [[nodiscard]] const Gpu::Submission& ready() const;
    void consumed(const Gpu::Submission& read);

   private:
    friend class ImageReader;
    using Access = Systems::Detail::SurfaceFrameCoordinator::FrameAccess<ImageAccess>;
    explicit ImageLease(std::shared_ptr<ImageReadState> owner, std::optional<Access> access = {})
        : owner_(std::move(owner)), access_(std::move(access)) {}
    std::shared_ptr<ImageReadState> owner_;
    std::optional<Access> access_;
};

class ImageReader {
   public:
    ImageReader() = default;
    explicit ImageReader(const ImageSource& source);
    ImageReader(const ImageReader&) = delete;
    ImageReader(ImageReader&&) noexcept = default;
    ImageReader& operator=(ImageReader&&) noexcept = default;

    [[nodiscard]] bool closed() const;
    [[nodiscard]] std::optional<ImageLease> acquire(Gpu::Queue& queue);
    // Ignore the current publication after a failed upstream DAG step.
    void invalidate();
    [[nodiscard]] ImageReceipt receipt() const;
    void presented(std::uint64_t version);

   private:
    std::shared_ptr<ImageReadState> state_;
};

}  // namespace Corona
