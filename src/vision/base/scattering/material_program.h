#pragma once
#include "base/scattering/material.h"

namespace vision {
namespace material_detail {
[[nodiscard]] ocarina::Float3 clamp_ns(ocarina::Float3 ns, ocarina::Float3 ng, const ocarina::Float3 &w);

inline ShadingFrame apply_program_normal(const Interaction &it, const ocarina::Float4 &n) {
    using namespace ocarina;
    ShadingFrame frame = it.shading;
    $if(n.w > 0.f) { frame.update(clamp_ns(frame.to_world(Float3{n.xyz()}), it.ng, it.wo)); };
    return frame;
}
} // namespace material_detail

// Optional interface for programs whose resources are resolved by a material
// ID, never by the representative object chosen by Polymorphic::dispatch.
struct MaterialProgram {
    virtual bool programmed() const noexcept = 0;
    virtual ocarina::Float4 program_normal(const Interaction &it) const noexcept = 0;
    virtual ocarina::Float program_alpha(const Interaction &it) const noexcept = 0;
protected:
    ~MaterialProgram() = default;
};

inline const MaterialProgram *material_program(const Material *material) noexcept {
    auto *p = dynamic_cast<const MaterialProgram *>(material);
    return p && p->programmed() ? p : nullptr;
}
} // namespace vision
