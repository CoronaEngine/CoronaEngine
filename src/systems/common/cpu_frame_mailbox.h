#pragma once

#include <shared/presentation/cpu_frame_queue.h>
#include "image/image_source.h"

namespace Corona {

// Only the engine adapts a CPU queue to a display layer.
class CpuFrameMailbox final : public CpuFrameQueue {
   public:
    using CpuFrameQueue::CpuFrameQueue;
    [[nodiscard]] ImageSource source() const { return ImageSource::from_cpu(frame_source()); }
};

}  // namespace Corona
