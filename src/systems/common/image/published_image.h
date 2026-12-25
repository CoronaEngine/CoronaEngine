#pragma once

#include <kernel/entity_id.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

#include "image_source.h"
#include "image_frame_metadata.h"
#include <core/shared_data_hub.h>
#include "systems/common/image/surface_frame_coordinator.h"

namespace Corona::Systems::Detail {

struct PublishedImageSlot {
    explicit PublishedImageSlot(EntityId handle) : image_handle(handle) {
        (void)coordinator.activate(handle);
        snapshot = coordinator.capture(handle);
    }
    const EntityId image_handle;
    SurfaceFrameCoordinator coordinator;
    SurfaceFrameCoordinator::Snapshot snapshot;
    std::atomic_bool claimed{false};
    std::atomic_bool retired{false};
};

// One allocation lifetime, independent of the window's lifetime. A retired
// source cannot reacquire an ECS handle recycled for a different texture.
class PublishedImage {
   public:
    PublishedImage() = default;

    explicit PublishedImage(EntityId image_handle)
        : state_(image_handle == 0 ? nullptr : std::make_shared<PublishedImageSlot>(image_handle)) {}

    [[nodiscard]] ImageSource source() const {
        return state_ ? ImageSource(state_) : ImageSource{};
    }

    [[nodiscard]] auto acquire_write(Corona::SharedDataHub& hub) const {
        using Access = SurfaceFrameCoordinator::FrameAccess<Corona::ImageAccess>;
        if (!state_) {
            return std::optional<Access>{};
        }
        return state_->coordinator.begin_frame(state_->snapshot, [&]() {
            return hub.image_write(state_->image_handle);
        });
    }

    [[nodiscard]] auto acquire_write(Corona::SharedDataHub& hub, ImageFrameMetadata& metadata) const {
        auto access = acquire_write(hub);
        // Event snapshots can lag behind a producer replacing the image in the
        // same slot. Resolve all sampling metadata while holding that slot's lock.
        metadata = access && access->images() ? access->images()->metadata : ImageFrameMetadata{};
        return access;
    }

    // Invalidate the previous publication before any write reaches the native
    // queue. The producer records even an intermediate submission so an aborted
    // overwrite can still be retired safely. Metadata is published last.
    [[nodiscard]] auto begin_overwrite(Corona::SharedDataHub& hub) const {
        auto access = acquire_write(hub);
        if (access && access->images()) access->images()->metadata = {};
        return access;
    }

    // Nonblocking invalidation; the producer must wait without holding a
    // storage handle so an already-entered Display frame can finish writeback.
    [[nodiscard]] SurfaceFrameCoordinator::Retirement retire() const {
        if (state_) state_->retired = true;
        return state_ ? state_->coordinator.retire(state_->image_handle)
                      : SurfaceFrameCoordinator::Retirement{};
    }

   private:
    friend class Corona::ImageReader;
    std::shared_ptr<PublishedImageSlot> state_;
};

}  // namespace Corona::Systems::Detail
