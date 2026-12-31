#pragma once

namespace vision::material_graph {

// These are the only paths emitted by the programmed Principled BSDF. Each
// is present even if none of the authored materials uses it in this scene.
enum class Profile { Opaque, Metal, Glass, Translucent, Layered, Graph };

// The inputs are the exact scalar values encoded for the GPU. Never classify
// a varying input by its average, or round nearly pure metals/glass to pure.
[[nodiscard]] constexpr Profile profile_for(bool literals_or_base_image, bool two_sided,
                                            float metallic, float transmission, float coat, float sheen) {
    if (!literals_or_base_image || sheen != 0.f) return Profile::Graph;
    if (transmission == 0.f) {
        if (coat != 0.f) return Profile::Layered;
        if (metallic == 0.f) return Profile::Opaque;
        // A one-sided metal has zero effective metallic on back faces.
        if (two_sided && metallic == 1.f) return Profile::Metal;
        return Profile::Layered;
    }
    if (coat != 0.f || metallic != 0.f) return Profile::Graph;
    return transmission == 1.f ? Profile::Glass : Profile::Translucent;
}

} // namespace vision::material_graph
