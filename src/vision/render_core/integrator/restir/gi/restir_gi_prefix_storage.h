#pragma once

#include "base/using.h"
#include "restir_gi_denoiser.h"

namespace vision {
struct ReSTIRGICameraParam {
    array<float4, 8> columns{}; // current world-to-camera, camera-to-raster
};

// A queued node overlays hit/virtual/flags with its native image transform.
struct ReSTIRGIPrefixPlane {
    uint4 hit_words{};
    float4 origin_distance{}, direction_vertex{}, throughput_flags{};
    uint4 interiors_branch{}; // PT path: etaScale bits, incoming ideal-path flag, branch, flags
    float4 virtual_position{};
};
// The native compact guide has explicit depth motion. It needs view Z,
// but not the terminal's distance or virtual XYZ after Build.
struct ReSTIRGICompactPrefix {
    uint4 hit_words{};
    float4 origin_depth{}, direction_vertex{}, throughput_flags{};
    uint4 controls{};
};
struct ReSTIRGIPrefixAux {
    array<float, 3> prefix_throughput{}; // Fill's sampled GI beta, full FP32
    uint di_throughput{}; // deterministic Build beta, R11G11B10
    uint2 packed_motion{}; // binary16 XYZ motion, then 2 plane bits and 1 DI reflection bit
};
static_assert(sizeof(ReSTIRGIPrefixPlane) == 96u);
static_assert(sizeof(ReSTIRGICompactPrefix) == 80u);
static_assert(sizeof(ReSTIRGIPrefixAux) == 24u);
}
VISION_GPU_PARAMS(vision, ReSTIRGICameraParam, columns) {};
OC_STRUCT(vision, ReSTIRGIPrefixPlane, hit_words, origin_distance, direction_vertex,
          throughput_flags, interiors_branch, virtual_position) {};
OC_STRUCT(vision, ReSTIRGICompactPrefix, hit_words, origin_depth, direction_vertex,
          throughput_flags, controls) {};
OC_STRUCT(vision, ReSTIRGIPrefixAux, prefix_throughput, di_throughput, packed_motion) {};

namespace vision::restir_gi {
constexpr uint PrefixInvalid = 0xffffffffu, PrefixQueued = 0xfffffffeu;
constexpr uint PrefixDominantBit = 1u << 8u;

// Build starts at branch 1 and appends a two-bit lobe (1 or 2) per
// continuation. At five vertices its largest code is 0x1aa, leaving
// 0x1fe/0x1ff for queued/invalid. Keep every bit of distance and plane in w.
constexpr uint PrefixVertexLimit = 5u;
static_assert(PrefixVertexLimit <= 5u, "Widen the stable branch encoding for deeper prefixes");

// The root contributes one even bit. Transmission appends 01, reflection
// appends 10. A second even bit therefore identifies a refracted path.
[[nodiscard]] inline Bool prefix_has_transmission(const Uint &branch) noexcept {
    Uint bits = branch & 0x155u;
    return (bits & (bits - 1u)) != 0u;
}

// A fully rough mixed surface can use ordinary diffuse reuse.
[[nodiscard]] inline Bool pt_transmissive(const Float &weight, const Float &roughness) noexcept {
    return weight > 0.f && (weight >= 1.f || roughness < 1.f);
}

// Three 9-bit branches leave room for a first-hit transmission flag.
constexpr uint PrefixTransmissionBit = 1u << 27u;

template<typename Header>
[[nodiscard]] inline auto pack_prefix_header(const Header &header) noexcept {
    return make_uint2((header.x & 0x1ffu) | ((header.y & 0x1ffu) << 9u) |
                      ((header.z & 0x1ffu) << 18u), header.w);
}

template<typename Packed>
[[nodiscard]] inline auto unpack_prefix_header(const Packed &packed) noexcept {
    auto branch = [&](uint shift) {
        const auto code = (packed.x >> shift) & 0x1ffu;
        return ocarina::select(code >= 0x1feu, code | ~0x1ffu, code);
    };
    return make_uint4(branch(0u), branch(9u), branch(18u), packed.y);
}

template<typename Buffer>
struct PrefixHeaders {
    Buffer packed;
    [[nodiscard]] Uint4 read(const Uint &index, Bool *transmissive = nullptr) const noexcept {
        auto value = field2d_view(packed).read_at(index);
        if (transmissive) *transmissive = (value.x & PrefixTransmissionBit) != 0u;
        return unpack_prefix_header(value);
    }
    void write(const Uint &index, const Uint4 &header, const Bool &transmissive = Bool{false}) {
        auto value = pack_prefix_header(header);
        value.x |= ocarina::select(transmissive, PrefixTransmissionBit, 0u);
        field2d_view(packed).write_at(index, value);
    }
};
template<typename Buffer>
PrefixHeaders(const Buffer &) -> PrefixHeaders<const Buffer &>;

// A continuation appends a lobe to branch 1. A split keeps the root
// but queues both children. Neither case can use a camera-only visit.
[[nodiscard]] inline Bool pt_prefix_camera_only(const Uint4 &header) noexcept {
    return header.x == 1u && header.y == PrefixInvalid && header.z == PrefixInvalid;
}

inline void pt_prefix_aux_init(ReSTIRGIPrefixAuxVar &aux) noexcept {
    aux.prefix_throughput.set(Float3{make_float3(1.f)});
    aux.di_throughput = 0u;
    aux.packed_motion = make_uint2(0u);
}
inline void pt_prefix_aux_store_controls(ReSTIRGIPrefixAuxVar &aux, const Uint &plane,
                                         const Bool &di_reflection) noexcept {
    // Build always finalizes the controls, including plane 3 (no receiver).
    aux.packed_motion.y = (aux.packed_motion.y & 0xffffu) | ((plane & 3u) << 16u) |
                          ocarina::select(di_reflection, 1u << 18u, 0u);
}
[[nodiscard]] inline Uint pt_prefix_aux_plane(const ReSTIRGIPrefixAuxVar &aux) noexcept {
    return (aux.packed_motion.y >> 16u) & 3u;
}
[[nodiscard]] inline Bool pt_prefix_aux_di_reflection(const ReSTIRGIPrefixAuxVar &aux) noexcept {
    return (aux.packed_motion.y & (1u << 18u)) != 0u;
}

// PT Build retains the queue representation above until a plane terminates.
// Terminal records reuse dead queue fields for exact FP32 guide data.
constexpr uint PtPrefixDepthMask = 0x3cu;
constexpr uint PtPrefixConsumedBit = 1u << 6u;
constexpr uint PtPrefixIdealPathBit = 1u << 7u;
constexpr uint PtPrefixControlMask = 0xfcu;
constexpr uint PtPrefixGuideMask = 0xffff0003u;

[[nodiscard]] inline Uint pt_prefix_depth(const ReSTIRGIPrefixPlaneVar &node) noexcept {
    return (node.interiors_branch.w & PtPrefixDepthMask) >> 2u;
}
[[nodiscard]] inline Bool pt_prefix_consumed(const ReSTIRGIPrefixPlaneVar &node) noexcept {
    return (node.interiors_branch.w & PtPrefixConsumedBit) != 0u;
}
[[nodiscard]] inline Bool pt_prefix_ideal_path(const ReSTIRGIPrefixPlaneVar &node) noexcept {
    return (node.interiors_branch.w & PtPrefixIdealPathBit) != 0u;
}
[[nodiscard]] inline Bool pt_prefix_guide_valid(const ReSTIRGIPrefixPlaneVar &node) noexcept {
    return (node.interiors_branch.w & 1u) != 0u;
}
inline void pt_prefix_store_controls(ReSTIRGIPrefixPlaneVar &node, const Uint &depth,
                                     const Bool &consumed, const Bool &ideal_path) noexcept {
    // Build terminates at at most five vertices; the depth remains an exact
    // integer. Always encode transport controls, including without denoising.
    node.interiors_branch.w = (depth << 2u) |
        ocarina::select(consumed, PtPrefixConsumedBit, 0u) |
        ocarina::select(ideal_path, PtPrefixIdealPathBit, 0u);
}
inline void pt_prefix_store_guide(ReSTIRGIPrefixPlaneVar &node, const reblur::GuideVar &guide) noexcept {
    node.origin_distance = make_float4(guide.normal_roughness.xyz(), node.origin_distance.w);
    node.direction_vertex = make_float4(node.direction_vertex.xyz(), guide.normal_roughness.w);
    node.throughput_flags = make_float4(guide.diffuse_factor.xyz(), guide.diffuse_factor.w);
    node.interiors_branch.x = ocarina::as<uint>(Float{guide.specular_factor.y});
    node.interiors_branch.y = ocarina::as<uint>(Float{guide.specular_factor.z});
    // Preserve the actual FP32 Guide motion. The producer's nominal half
    // roundtrip can be optimized away by GPU code generation; Y lives in its
    // separate FP32 buffer rather than forcing a new quantization boundary.
    node.interiors_branch.z = ocarina::as<uint>(Float{guide.specular_factor.x});
    node.interiors_branch.w = (node.interiors_branch.w & PtPrefixControlMask) |
        (guide.identity.w & PtPrefixGuideMask);
}
[[nodiscard]] inline reblur::GuideVar pt_prefix_decode_guide(const ReSTIRGIPrefixPlaneVar &node,
                                                            const Uint &branch, const Uint &material,
                                                            const Float &motion_y) noexcept {
    reblur::GuideVar guide;
    guide.position = make_float4(0.f);
    guide.identity = make_uint4(0u);
    guide.normal_roughness = make_float4(0.f, 0.f, 1.f, 1.f);
    guide.diffuse_factor = make_float4(1.f, 1.f, 1.f, 0.f);
    guide.specular_factor = guide.diffuse_factor;
    $if(pt_prefix_guide_valid(node)) {
        guide.position = node.virtual_position;
        guide.identity = make_uint4(node.hit_words.x, material, branch,
                                   node.interiors_branch.w & PtPrefixGuideMask);
        guide.normal_roughness = make_float4(node.origin_distance.xyz(), node.direction_vertex.w);
        guide.diffuse_factor = node.throughput_flags;
        guide.specular_factor = make_float4(ocarina::as<float>(Uint{node.interiors_branch.z}),
            ocarina::as<float>(Uint{node.interiors_branch.x}),
            ocarina::as<float>(Uint{node.interiors_branch.y}),
            motion_y);
    };
    return guide;
}

[[nodiscard]] inline ReSTIRGIPrefixPlaneVar unpack_terminal(const ReSTIRGICompactPrefixVar &p) noexcept {
    ReSTIRGIPrefixPlaneVar node;
    node.hit_words = p.hit_words;
    node.origin_distance = p.origin_depth;
    node.direction_vertex = p.direction_vertex;
    node.throughput_flags = p.throughput_flags;
    node.interiors_branch = p.controls;
    node.virtual_position = make_float4(0.f, 0.f, 0.f, p.origin_depth.w);
    return node;
}

template<typename Buffer>
struct CompactTerminals {
    const Buffer &planes;
    [[nodiscard]] ReSTIRGIPrefixPlaneVar read(const Uint &index) const noexcept {
        return unpack_terminal(field2d_view(planes).read_at(index));
    }
};
template<typename Buffer>
CompactTerminals(const Buffer &) -> CompactTerminals<Buffer>;

struct PrefixStorage {
    mutable ocarina::BindlessArrayBuffer<ReSTIRGIPrefixPlane> planes;
    mutable ocarina::BindlessArrayBuffer<ReSTIRGICompactPrefix> compact_planes;
    // With GI off, plane zero has no Fill consumer. Keep just the dominant
    // DI terminal in its first two words per pixel. Split children still
    // queue in planes one and two, even when the dominant terminal changes.
    mutable ocarina::BindlessArrayBuffer<uint4> di_words;
    bool compact;
    mutable PrefixHeaders<ocarina::BindlessArrayBuffer<uint2>> headers;
    mutable ocarina::BindlessArrayBuffer<float4> stable_radiance;
    Uint pixel_count;
    NativeReblurStorage denoiser;
    [[nodiscard]] ReSTIRGIPrefixPlaneVar read(const Uint &plane, const Uint &pixel = dispatch_id()) const noexcept {
        if (compact) return unpack_terminal(field2d_view(compact_planes).read_at(plane * pixel_count + pixel));
        return field2d_view(planes).read_at(plane * pixel_count + pixel);
    }
    void write(const Uint &plane, const ReSTIRGIPrefixPlaneVar &value) const noexcept {
        if (!compact) {
            field2d_view(planes).write_at(plane * pixel_count + dispatch_id(), value);
            return;
        }
        ReSTIRGICompactPrefixVar p;
        p.hit_words = value.hit_words;
        p.origin_depth = make_float4(value.origin_distance.xyz(), value.virtual_position.w);
        p.direction_vertex = value.direction_vertex;
        p.throughput_flags = value.throughput_flags;
        p.controls = value.interiors_branch;
        field2d_view(compact_planes).write_at(plane * pixel_count + dispatch_id(), p);
    }
    void write_di_receiver(const Uint &index, const ReSTIRGIPrefixPlaneVar &node) const noexcept {
        field2d_view(di_words).write_at(index * 2u, node.hit_words);
        const Float4 view = make_float4(node.direction_vertex.xyz(), node.virtual_position.w);
        field2d_view(di_words).write_at(index * 2u + 1u, as<uint4>(view));
    }
    [[nodiscard]] ReSTIRGIPrefixPlaneVar read_di_receiver(const Uint &index) const noexcept {
        ReSTIRGIPrefixPlaneVar node;
        node.hit_words = field2d_view(di_words).read_at(index * 2u);
        node.direction_vertex = as<float4>(field2d_view(di_words).read_at(index * 2u + 1u));
        node.virtual_position.w = node.direction_vertex.w;
        return node;
    }
    void enqueue(const Uint &plane, const ReSTIRGIPrefixPlaneVar &node) const noexcept;
    [[nodiscard]] ReSTIRGIPrefixPlaneVar dequeue(const Uint &plane) const noexcept;
};
}
