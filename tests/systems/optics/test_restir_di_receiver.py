"""Run the production ReSTIR DI receiver gates and tiled history addressing on the CPU."""
from _restir_cpu import ROOT, body, compile_run


def test_restir_di_material_input_sharing():
    path = ROOT / "src/vision/render_core/integrator/restir/gi/restir_gi_pt.h"
    source = path.read_text(encoding="utf-8")
    gate = "".join(body(source, "struct SharedMaterialInputs")) + ";\n"
    gate += "".join(body(source, "inline SharedMaterialInputs shared_material_inputs("))
    program = r"""
#include <iostream>
#include <map>
#include <string_view>
struct Slot {
    std::string_view type;
    bool valid() const { return !type.empty(); }
    const Slot *node() const { return this; }
    auto impl_type() const { return type; }
};
struct Material {
    std::string_view type = "principled_bsdf";
    std::map<std::string_view, Slot> slots;
    auto impl_type() const { return type; }
    const Slot *input_slot(std::string_view name) const {
        auto it = slots.find(name);
        return it == slots.end() ? nullptr : &it->second;
    }
};
__GATE__
int main() {
    Material m;
    m.slots["normal"] = {"image"};
    auto none = [&] { auto g = shared_material_inputs(&m); return !g.base && !g.specular; };
    if (!none()) return 1;
    for (std::string_view name : {"color", "roughness", "spec_tint", "metallic"}) {
        for (auto type : {"", "number", "constant"}) {
            m.slots[name] = {type};
            if (!none()) return 2;
        }
        for (auto type : {"image", "math", "mix"}) {
            m.slots[name] = {type};
            auto g = shared_material_inputs(&m);
            bool base = name == "color" || name == "roughness";
            if (g.base != base || g.specular == base) return 3;
            m.type = "diffuse";
            if (!none()) return 4;
            m.type = "principled_bsdf";
        }
        m.slots[name] = {"number"};
    }
    m.slots["color"] = {"image"};
    m.slots["metallic"] = {"math"};
    auto both = shared_material_inputs(&m);
    if (!both.base || !both.specular) return 5;
    std::cout << "PASS direct material input sharing for Principled graphs only";
}
"""
    compile_run(program.replace("__GATE__", gate), "restir-di-material-inputs")


def test_restir_di_receiver_history():
    base = ROOT / "src/vision/render_core/integrator/restir/di"
    common = (base / "common.h").read_text(encoding="utf-8")
    reuse = (base / "reuse.h").read_text(encoding="utf-8")
    reservoir = (base / "reservoir.h").read_text(encoding="utf-8")
    functions = [body(src, token) for src, token in [
        (common, "inline Bool valid_surface("),
        (reuse, "inline Bool reuse_similar("),
        (reuse, "inline Bool same_shadow_receiver("),
        (reuse, "inline Bool same_material_receiver("),
        (reservoir, "inline Uint reservoir_index("),
    ]]
    program = r"""
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

using Uint = unsigned;
using uint = unsigned;
using Bool = bool;
using std::abs;
using std::max;
using float3 = std::array<float, 3>;
using uint3 = std::array<uint, 3>;
using Uint4 = std::array<uint, 4>;
using Float = float;
struct uint2 { uint x, y; };
using Uint2 = uint2;
Uint2 operator/(Uint2 v, uint d) { return {v.x / d, v.y / d}; }
Uint2 operator%(Uint2 v, uint d) { return {v.x % d, v.y % d}; }
struct Surface {
    float3 position{}, normal{0, 0, 1}, geometric_normal{0, 0, 1};
    float depth{10};
    Uint plane_hash{};
};
float dot(const float3 &a, const float3 &b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
template<class T> auto as(const float3 &v) { return std::bit_cast<T>(v); }
bool all(bool value) { return value; }
void check(bool x, const char *msg) { if (!x) throw std::runtime_error(msg); }
__FUNCTIONS__
int main() {
    Surface receiver, history;
    check(reuse_similar(receiver, history), "same receiver must reuse history");
    receiver.plane_hash = (1u << 24u) | 7u;
    for (uint hash : {0u, (1u << 24u) | 8u, (2u << 24u) | 7u, receiver.plane_hash}) {
        history.plane_hash = hash;
        check(reuse_similar(receiver, history) == (hash == receiver.plane_hash),
              "matching position and normal cannot authorize reuse across stable plane branches");
    }
    for (float angle : {34.f, 36.f}) {
        const float radians = angle * 3.14159265f / 180.f;
        history.normal = {std::sin(radians), 0.f, std::cos(radians)};
        check(reuse_similar(receiver, history) == (angle < 35.f), "receiver normal gate");
    }
    history = receiver;
    for (float depth : {-1.f, 8.99f, 9.f, 11.f, 11.01f}) {
        history.depth = depth;
        check(reuse_similar(receiver, history) == (depth >= 9.f && depth <= 11.f), "receiver depth gate");
    }
    history = receiver;
    check(same_shadow_receiver(receiver, history), "identical shadow endpoints");
    history.position[0] = .1f;
    check(!same_shadow_receiver(receiver, history), "moving receiver must refresh visibility");
    history = receiver;
    history.geometric_normal[0] = .1f;
    check(!same_shadow_receiver(receiver, history), "changed geometric normal must refresh visibility");
    const Uint4 hit{7, 11, 0x3e800000, 0x3f000000}, view{0, 0, 0xbf800000, 0x01000007};
    history = receiver;
    check(same_material_receiver(receiver, history, hit, view, hit, view), "identical shared-plane receiver");
    for (int k = 0; k < 4; ++k) {
        auto other_hit = hit, other_view = view;
        other_hit[k] ^= 1;
        other_view[k] ^= 1;
        check(!same_material_receiver(receiver, history, hit, view, other_hit, view), "changed primitive or barycentrics");
        check(!same_material_receiver(receiver, history, hit, view, hit, other_view), "changed view or branch");
    }
    history.position[2] = .01f;
    check(!same_material_receiver(receiver, history, hit, view, hit, view), "moving receiver");
    for (uint2 extent : {uint2{1,1}, {16,16}, {17,31}, {33,17}}) {
        const uint slice_size = ((extent.x + 15) / 16) * ((extent.y + 15) / 16) * 256;
        std::vector<bool> seen(slice_size * 3, false);
        for (uint slice = 0; slice < 3; ++slice) {
            for (uint y = 0; y < extent.y; ++y) for (uint x = 0; x < extent.x; ++x) {
                const uint index = reservoir_index(extent, {x,y}, slice);
                check(index >= slice * slice_size && index < (slice+1) * slice_size && !seen[index],
                      "history pixel or slice alias");
                seen[index] = true;
            }
        }
    }
    std::cout << "PASS ReSTIR DI receiver rejection, exact visibility reuse and three tiled slices";
}
"""
    compile_run(program.replace("__FUNCTIONS__", "\n".join(head + block for head, block in functions)),
                "restir-di-receiver")


def test_restir_di_temporal_target_reuse():
    source = (ROOT / "src/vision/render_core/integrator/restir/di/reuse.h").read_text(encoding="utf-8")
    helpers = "\n".join("".join(body(source, token)) for token in ("inline Float pair_balance(", "inline void stream_pair("))
    program = r"""
#include <iostream>
#include <stdexcept>
#define $if if
#define $else else
using Float = float;
struct Context {};
struct Surface {};
struct ResolvedLight {};
struct SampledWavelengths {};
struct ReservoirVar {
    unsigned light_index{}, packed_uv{};
    float target{3}, weight{1}, count{2};
};
struct HistoryInput { ReservoirVar reservoir; Surface surface; };
bool valid_reservoir(const ReservoirVar &r) { return r.count > 0.f && r.target > 0.f; }
bool same_shadow_receiver(Surface, Surface) { return true; }
float select(bool b, float x, float y) { return b ? x : y; }
int calls = 0;
float reference = 0;
float history_target(Context, ResolvedLight, unsigned, HistoryInput, SampledWavelengths, bool) {
    ++calls;
    return reference;
}
void stream_reservoir(ReservoirVar& out, unsigned, unsigned, float, float weight, float, float) {
    out.weight = weight;
}
__HELPERS__
int main() {
    for (float target : {0.f, 1.75f}) {
        reference = target;
        calls = 0;
        ReservoirVar before, after;
        float a = 0.f, b = 0.f;
        stream_pair({}, before, a, {}, {}, {}, {}, 2.f, 2.f, .25f, {});
        if (calls != 1) throw std::runtime_error("unmatched receiver must evaluate the target");
        stream_pair({}, after, b, {}, {}, {}, {}, 2.f, 2.f, .25f, {}, target);
        if (calls != 1 || a != b || before.weight != after.weight)
            throw std::runtime_error("cached target changed pairwise MIS or repeated evaluation");
    }
    std::cout << "PASS ReSTIR DI temporal target reuse";
}
"""
    compile_run(program.replace("__HELPERS__", helpers), "restir-di-temporal-target")


def test_restir_di_spatial_reads_completed_current_frame():
    source = (ROOT / "src/vision/render_core/integrator/restir/di/reservoir.h").read_text(encoding="utf-8")
    schedule = "".join(body(source, "inline auto final_reservoir_slice(")) + "".join(body(source, "struct ReuseSchedule {")) + ";"
    program = r"""
#include <iostream>
using uint = unsigned;
__SCHEDULE__
int main() {
    for (bool shared : {false, true})
    for (bool temporal : {false, true})
    for (bool spatial : {false, true}) {
        ReuseSchedule plan{temporal, spatial, shared};
        for (uint frame = 0; frame < 6; ++frame) {
            uint input = plan.initial_slice(frame);
            uint output = plan.final_slice(frame);
            if (input > 1 || output > 1) return 1;
            if (shared && output != (frame & 1u)) return 2; // GI retires the opposite slice.
            if (temporal && frame && input == plan.final_slice(frame - 1)) return 3;
            if (plan.separate_spatial() != (input != output)) return 4;
            if (spatial && !temporal && !plan.separate_spatial()) return 5;
            if (!shared && spatial != plan.separate_spatial()) return 6;
            if (!spatial && input != output) return 7;
        }
    }
    std::cout << "PASS DI spatial source and history slots";
}
"""
    compile_run(program.replace("__SCHEDULE__", schedule), "restir-di-spatial-slices")


def test_restir_di_only_terminal_roundtrip_preserves_split_queue():
    src = (ROOT / "src/vision/render_core/integrator/restir/gi/restir_gi_prefix_storage.h").read_text(encoding="utf-8")
    methods = "".join(body(src, "void write_di_receiver(")) + "".join(body(src, "ReSTIRGIPrefixPlaneVar read_di_receiver("))
    program = r"""
#include <array>
#include <bit>
#include <iostream>
using Uint = unsigned;
using Uint4 = std::array<unsigned, 4>;
struct Float4 {
    float x, y, z, w;
    Float4 xyz() const { return *this; }
};
Float4 make_float4(Float4 a, float w) { a.w = w; return a; }
using uint4 = Uint4;
using float4 = Float4;
template<class T, class S> T as(S s) { return std::bit_cast<T>(s); }
struct ReSTIRGIPrefixPlaneVar {
    Uint4 hit_words;
    Float4 direction_vertex, virtual_position;
};
struct View {
    std::array<Uint4, 36> words{};
    void write_at(Uint i, Uint4 v) { words.at(i) = v; }
    Uint4 read_at(Uint i) { return words.at(i); }
};
View &field2d_view(View &v) { return v; }
struct Storage {
    mutable View di_words;
    __METHODS__
};
int main() {
    Storage storage;
    // Two pixels, six uint4 words per full plane. Children start at word 12.
    for (Uint i = 0; i < 36; ++i) storage.di_words.words[i].fill(i);
    for (Uint i : {1u, 0u}) {
        ReSTIRGIPrefixPlaneVar n{{i, 8u, 0x7fc00001u, 7u}, {-.25f, .75f, .125f, 3.f}, {0, 0, 0, 5.25f + i}};
        storage.write_di_receiver(i, n);
    }
    for (Uint i : {0u, 1u}) {
        auto n = storage.read_di_receiver(i);
        if (n.hit_words != Uint4{i, 8u, 0x7fc00001u, 7u} || n.virtual_position.w != 5.25f+i ||
            n.direction_vertex.x != -.25f || n.direction_vertex.y != .75f || n.direction_vertex.z != .125f) return 1;
    }
    for (Uint i = 4; i < 36; ++i)
        if (storage.di_words.words[i] != Uint4{i,i,i,i}) return 2;
    std::cout << "PASS standalone DI receiver";
}
"""
    compile_run(program.replace("__METHODS__", methods), "restir-di-terminal")
