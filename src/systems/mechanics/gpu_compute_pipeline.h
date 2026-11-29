#pragma once

#include <corona/gpu.h>
#include <Compiler/ShaderLanguageConverter.h>
#include <memory>
#include <source_location>
#include <utility>

#include "gpu_performance.h"

namespace Corona::Systems {

// Mechanics executes through Vulkan. Do not compile unused GLSL/HLSL outputs.
// Keep Horizon's EDSL reflection, binding mode and column-major matrices.
template <class F>
Gpu::ComputePipeline<> make_compute_pipeline(
    F&& shader, ktm::uvec3 threads,
    const std::source_location& location = std::source_location::current()) {
    GpuPerformance::Scope timing{"pipeline.compile"};
    EmbeddedShader::CompilerOption options;
    options.compileGLSL = false;
    options.compileHLSL = false;
    options.enableMatrixColumnMajor = true;
    return ::ComputePipeline<>(std::forward<F>(shader), threads, options, location);
}

}  // namespace Corona::Systems
