#pragma once

#include <corona/gpu.h>

#include "Codegen/BuiltinVariate.h"
#include "Codegen/ControlFlows.h"
#include "Codegen/CustomLibrary.h"
#include "Codegen/TypeAlias.h"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// clang-format off
#include SLANG(shaders/follow_camera_vert.slang)
#include SLANG(shaders/follow_camera_frag.slang)
#include GLSL(shaders/image_readback.comp.glsl)
#include GLSL(shaders/optics_ui_warp.comp.glsl)
#include GLSL(shaders/optics_composite.comp.glsl)
// clang-format on

struct Hardware {
    Corona::Gpu::HardwareImage uiDepthImage;
    Corona::Gpu::Queue executor;
    // Horizon 移除了 HardwareExecutor::last_receipt()，Hardware 自己记住最后一次提交。
    Corona::Gpu::Submission last_receipt;

    // === Shader pipelines ===
    bool shaderHasInit = false;
    std::optional<Corona::Gpu::RasterPipeline<follow_camera_vert_slang_t, follow_camera_frag_slang_t>> followCameraPipeline;
    std::optional<Corona::Gpu::ComputePipeline<image_readback_comp_glsl_t>> screenshotReadbackPipeline;
    std::optional<Corona::Gpu::ComputePipeline<optics_ui_warp_comp_glsl_t>> opticsUiWarpPipeline;
    std::optional<Corona::Gpu::ComputePipeline<optics_composite_comp_glsl_t>> opticsCompositePipeline;
    EmbeddedShader::Array<ktm::fvec4> visionDisplayPixels;
    EmbeddedShader::Texture2D<ktm::fvec4> visionDisplayImage;
    EmbeddedShader::Uint2 visionDisplayExtent;
    std::optional<Corona::Gpu::ComputePipeline<>> visionDisplayPipeline;

    struct MaterialInfo {
        bool textured;
        std::array<float, 4> materialColor;
    };
};
