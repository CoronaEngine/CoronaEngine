#pragma once

#include <core/gpu.h>

#include "vision_display_kernel.h"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

struct Hardware {
    HardwareImage uiDepthImage;
    Corona::Gpu::Queue executor;
    // Horizon 移除了 HardwareExecutor::last_receipt()，Hardware 自己记住最后一次提交。
    Corona::Gpu::Submission last_receipt;

    // === Shader pipelines ===
    bool shaderHasInit = false;
    std::optional<RasterPipeline<>> followCameraPipeline;
    std::optional<ComputePipeline<>> screenshotReadbackPipeline;
    std::optional<ComputePipeline<>> opticsUiWarpPipeline;
    std::optional<ComputePipeline<>> opticsCompositePipeline;
    std::optional<Corona::Systems::VisionDisplayKernel> visionDisplayPipeline;

    struct MaterialInfo {
        bool textured;
        std::array<float, 4> materialColor;
    };
};
