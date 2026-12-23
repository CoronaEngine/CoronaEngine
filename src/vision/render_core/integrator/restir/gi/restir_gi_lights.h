#pragma once

#include "../common.h"

namespace vision::restir_gi {

// Validates scene lights and retains the native light-table diagnostic buffers.
class NativeLightSampler final : private Toolkit {
    uint light_count_{}, triangle_count_{};
    bool feedback_enabled_{};
    GpuBuffer<uint4> lights_;
    mutable GpuBuffer<uint4> environment_nodes_;
    GpuBuffer<uint> proxy_counts_, proxy_indices_, control_;
    mutable GpuBuffer<uint2> environment_cube_;
    mutable GpuBuffer<float4> environment_mips_;

    void allocate_environment_tables() const;

public:
    void prepare();
    void update_resolution(uint2 resolution) noexcept;
    void download_validation(const fs::path &directory) const;
};
}// namespace vision::restir_gi
