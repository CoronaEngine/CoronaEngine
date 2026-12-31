#pragma once

#include "base/mgr/scene.h"
#include "base/shape.h"
#include "gpu_runtime/runtime.h"
#include <cstdlib>

namespace vision {

[[nodiscard]] inline ocarina::string pt_material_callable(const Scene &scene, const ocarina::Device &device) {
    using namespace ocarina;
    // Material code is a separate module. The raygen ABI does not depend on
    // which of the registered topologies are actually used by geometry.
    const auto &caps = device.capabilities();
    const auto *override_callable = std::getenv("VISION_PT_CALLABLE");
    const bool callable = caps.rayPipelineLibrary && caps.rayTracingPipeline && caps.rayQuery &&
                          !device.software_trace() && override_callable && string_view(override_callable) == "1";
    string material_source;
    if (callable) {
        bool coat = false;
        for (const auto &shape : scene.instances()) {
            const auto *m = shape->material().get();
            if (!m) continue;
            const auto *weight = m->input_slot("coat_weight");
            if (!weight || !weight->valid()) continue;
            if (weight->node()->impl_type() != "number") {
                coat = true;
                break;
            }
            const auto values = weight->average();
            if (values.empty() || values.front() != 0.f) {
                coat = true;
                break;
            }
        }
        // x = perceptual roughness, y = anisotropy, z = alpha floor,
        // w = coat selector. The generic path is also correct for late coats.
        material_source = "float4 ocEvaluate(float4 v) { float a = v.x * v.x;\n";
        if (coat) material_source += "if (v.w > 0.5f) return float4(a, a, 0.f, 0.f);\n";
        material_source += R"(
    float aspect = sqrt(1.f - v.y * 0.9f);
    return float4(max(v.z, a / aspect), max(v.z, a * aspect), 0.f, 0.f);
})";
        OC_INFO_FORMAT("PT callable: Principled GGX, coat specialization={}", coat);
    }
    return material_source;
}

}// namespace vision
