#pragma once

#include <Horizon.h>
#include <core/gpu_audit.h>

namespace Corona::Systems::GeometryDetail {

// Keep staging and destination resources alive until this batch's timeline
// completes. Waiting for queue idle here would also wait for unrelated renders.
class UploadBatch {
public:
    void record(HardwareExecutor::Command command, std::size_t bytes) {
        executor_ << std::move(command);
        bytes_ += bytes;
        // Bound staging memory even for a single mesh with several large maps.
        if (bytes_ >= 32 * 1024 * 1024) finish();
    }

    void finish() {
        if (!bytes_) return;
        Gpu::Audit::Scope audit{"Geometry", "upload"};
        executor_.commit().wait();
        bytes_ = 0;
    }

private:
    HardwareExecutor executor_;
    std::size_t bytes_ = 0;
};

} // namespace Corona::Systems::GeometryDetail
