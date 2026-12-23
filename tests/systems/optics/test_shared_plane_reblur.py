"""Exercise the production ReSTIR + ReBLUR route and lobe math with scalar CPU types."""
from unittest import SkipTest

from _restir_cpu import ROOT, body, compile_run

INTEGRATOR = ROOT / 'src/vision/render_core/integrator'


def test_shared_reblur_settings():
    source = (INTEGRATOR / 'rt.cpp').read_text(encoding='utf-8-sig')
    constants = (ROOT / 'src/vision/base/scattering/interaction.h').read_text(encoding='utf-8-sig')
    plane_count = next(line for line in constants.splitlines() if 'constexpr uint StablePlaneCount =' in line)
    requested = ''.join(body(source, 'bool native_reblur_requested() const'))
    getter = ''.join(body(source, 'DataWrap reblur_context_settings() const override'))
    program = r'''
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
using DataWrap = nlohmann::json;
using uint = unsigned;
__PLANE_COUNT__
struct Node {
    bool active = true;
    std::string type = "ReBLUR";
    DataWrap settings;
    bool open() const { return active; }
    bool enabled() const { return active; }
    std::string impl_type() const { return type; }
    DataWrap reblur_settings() const { return settings; }
};
struct Fixture {
    Node di, gi, filter;
    Node *di_settings_ = &di, *indirect_ = &gi, *denoiser_ = &filter;
    bool disabled = false;
    bool denoiser_runtime_disabled() const { return disabled; }
    __REQUESTED__
    __GETTER__
};
int main() {
    Fixture f;
    auto check = [&](const DataWrap &expected) {
        if (f.reblur_context_settings() != expected)
            throw std::runtime_error("Unexpected shared ReBLUR context: " + f.reblur_context_settings().dump());
    };
    for (float radius : {3.f, 30.f}) {
        const DataWrap parent{{"diffuse_prepass", 15.f}, {"specular_prepass", 40.f},
            {"min_radius", 1.f}, {"max_radius", radius}, {"max_history", 63.f}, {"anti_firefly", true}};
        f.filter.settings = parent;
        const DataWrap expected{{"policy", "shared-stable-planes-v1"},
                                {"planes", {{"count", 3u}, {"settings", parent}}}};
        check(expected);
        check(expected);
        if (parent != f.filter.settings) throw std::runtime_error("Context read changed the denoiser settings");
    }
    for (auto *node : {&f.di, &f.gi, &f.filter}) {
        node->active = false;
        check(DataWrap::object());
        node->active = true;
    }
    f.disabled = true;
    check(DataWrap::object());
    f.disabled = false;
    f.filter.type = "ReLAX";
    check(DataWrap::object());
    f.denoiser_ = nullptr;
    check(DataWrap::object());
    std::cout << "PASS ReBLUR shared context, user settings and inactive routes\n";
}
'''.replace('__REQUESTED__', requested).replace('__GETTER__', getter.replace(' override', '', 1))
    compile_run(program.replace('__PLANE_COUNT__', plane_count), 'shared-reblur-settings',
                [ROOT / 'third_party/nlohmann_json/single_include'])


def test_shared_reblur_signals():
    source = (INTEGRATOR / 'restir/gi/restir_gi_denoiser.h').read_text(encoding='utf-8-sig')
    gi = (INTEGRATOR / 'restir/gi/restir_gi.cpp').read_text(encoding='utf-8-sig')
    rt = (INTEGRATOR / 'rt.cpp').read_text(encoding='utf-8-sig')
    prefix = (INTEGRATOR / 'restir/gi/restir_gi_prefix_storage.h').read_text(encoding='utf-8-sig')
    constants = next(line for line in prefix.splitlines() if 'constexpr uint PrefixInvalid =' in line)
    compose_params = ''.join(body(rt, 'struct NativeReblurComposeParam'))
    compose = body(rt, 'Kernel compose_native =')[1]
    final = body(body(gi, 'void ReSTIRGI::compile_spatial(')[1], 'if (native_reblur)')[1]
    storage = ''.join(body(source, 'struct NativeReblurStorage'))
    helpers = '\n'.join(''.join(body(source, token)) for token in (
        'inline Float native_reblur_combine_hit(',
        'inline Float4 native_reblur_commit(',
        'inline Float4 native_reblur_merge_direct(',
    ))
    program = r'''
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#define $if if
using Float = float;
using Bool = bool;
using Uint = unsigned;
using uint = unsigned;
using std::abs;
struct Float3 { float x, y, z; };
struct Float4 { float x, y, z, w; Float3 xyz() const { return {x,y,z}; } };
using float4 = Float4;
Float3 make_float3(float x, float y, float z) { return {x,y,z}; }
Float3 make_float3(float v) { return {v,v,v}; }
using Bool3 = std::array<bool, 3>;
Bool3 operator!=(Float3 a, Float3 b) { return {a.x!=b.x,a.y!=b.y,a.z!=b.z}; }
bool any(Bool3 v) { return v[0] || v[1] || v[2]; }
Float4 make_float4(Float3 v, float w) { return {v.x,v.y,v.z,w}; }
Float3 operator+(Float3 a, Float3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
Float3 &operator+=(Float3 &a, Float3 b) { return a = a + b; }
Float3 operator*(Float3 a, float b) { return {a.x*b,a.y*b,a.z*b}; }
float dot(Float3 a, Float3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
template<typename T> struct GpuBuffer {
    std::array<T, 3> values{};
    mutable Uint reads{};
    Uint writes{};
    T read(Uint i) const { ++reads; return values.at(i); }
    void write(Uint i, T value) { ++writes; values.at(i) = value; }
};
namespace restir_gi {
__CONSTANTS__
__STORAGE__;
__HELPERS__
// The routing cases below use only exactly representable half values.
Float4 native_reblur_half(Float4 value) { return value; }
}
void expect(Float4 actual, Float4 expected) {
    auto near = [](float a, float b) { return std::abs(a-b) < 1e-5f; };
    if (!near(actual.x, expected.x) || !near(actual.y, expected.y) ||
        !near(actual.z, expected.z) || !near(actual.w, expected.w))
        throw std::runtime_error("Incorrect lobe radiance or hit distance");
}
struct uint4 { Uint x, y, z, w; };
using Uint4 = uint4;
template<typename T> using Buffer = GpuBuffer<T>;
Uint dispatch_id() { return 0; }
__COMPOSE_PARAMS__;
void compose_pixel(NativeReblurComposeParam &p) __COMPOSE__
void check_composition() {
    NativeReblurComposeParam p;
    p.bypass.write(0, {1,1,1,0});
    p.diffuse0.write(0, {2,0,0,0}); p.specular0.write(0, {4,0,0,0});
    p.diffuse1.write(0, {0,8,0,0}); p.specular1.write(0, {0,16,0,0});
    p.diffuse2.write(0, {0,0,32,0}); p.specular2.write(0, {0,0,64,0});
    // Invalid and queued slots can still contain radiance from an earlier frame.
    for (auto absent : {restir_gi::PrefixInvalid, restir_gi::PrefixQueued}) {
        for (Uint mask = 0; mask < 4; ++mask) {
            p.headers.write(0, {5u, (mask & 1u) ? 7u : absent, (mask & 2u) ? 9u : absent, 0u});
            compose_pixel(p);
            expect(p.output.read(0), {7, (mask & 1u) ? 25.f : 1.f, (mask & 2u) ? 97.f : 1.f, 1});
        }
    }
}
void check_final(Uint dominant, Bool shaded, Bool shared, Float gi_factor = 2.f, Float4 bypass = {2,4,6,0}) {
    const Uint index = 0;
    struct { Uint denoiser_di_active; float denoiser_di_factor, denoiser_gi_factor; } param{shared, .5f, gi_factor};
    struct Aux { Uint plane; };
    auto prefix_aux = [&](Uint) { return Aux{dominant}; };
    GpuBuffer<Float4> diffuse, specular, restir_gi_prefix_stable_;
    auto native_reblur_storage = [&] { return restir_gi::NativeReblurStorage{&diffuse, &specular, nullptr, 1}; };
    struct DirectSignals { Float4 diffuse, specular, bypass; };
    const Uint frame = 5, pixel = 13;
    Uint calls = 0;
    auto shade_direct = [&](Uint f, Uint p, Uint i) {
        if (f != frame || p != pixel || i != index || ++calls != 1) throw std::runtime_error("DI pixel");
        return DirectSignals{{4,0,0,4}, {0,12,0,8}, bypass};
    };
    const Float4 stable{1,2,3,0};
    restir_gi_prefix_stable_.values[index] = stable;
    Float3 diffuse_result{shaded ? 1.f : 0.f,0,0}, specular_result{0,shaded ? 3.f : 0.f,0};
    Float hit_distance = 2.f;
    __FINAL__
    if (calls != 1) throw std::runtime_error("missing DI shading or bypass");
    for (Uint plane = 0; plane < 3; ++plane) {
        Float4 d{}, s{};
        if (plane == dominant && shared) {
            d = shaded ? Float4{4,0,0,3} : Float4{2,0,0,4};
            s = shaded ? Float4{0,12,0,5} : Float4{0,6,0,8};
        } else if (plane == dominant && shaded) {
            d = {1,0,0,2};
            s = {0,3,0,2};
        }
        expect(diffuse.read(plane), d);
        expect(specular.read(plane), s);
    }
    const Uint accesses = shared && (gi_factor != 1.f || bypass.x || bypass.y || bypass.z);
    if (restir_gi_prefix_stable_.reads != accesses || restir_gi_prefix_stable_.writes != accesses)
        throw std::runtime_error("Unexpected stable emission buffer access");
    expect(restir_gi_prefix_stable_.values[index],
           shared ? make_float4(stable.xyz() * gi_factor + bypass.xyz() * .5f, 0.f) : stable);
}
int main() {
    using restir_gi::native_reblur_merge_direct;
    check_composition();
    const Float4 gi{2,2,2,10}, di{6,6,6,3};
    // The weighted radiances are 4 and 3. Distances must not be scaled by the user factors.
    expect(native_reblur_merge_direct(gi, di, .5f, 2.f), {7,7,7,7});
    expect(native_reblur_merge_direct(gi, di, 0.f, 2.f), {4,4,4,10});
    expect(native_reblur_merge_direct(gi, di, .5f, 0.f), {3,3,3,3});
    expect(native_reblur_merge_direct(gi, {0,0,0,99}, 1.f, 1.f), gi);
    expect(native_reblur_merge_direct({}, di, 1.f, 1.f), di);
    // Different colors distinguish luminance weighting from an arithmetic mean.
    expect(native_reblur_merge_direct({1,0,0,10}, {0,1,0,3}, 1.f, 1.f),
           {1,1,0,(.2126f*10+.7152f*3)/(.2126f+.7152f)});
    for (Uint plane : {0u, 1u, 2u, 3u, 0xffffffffu}) {
        check_final(plane, true, true);
        check_final(plane, false, true); // no eligible GI reservoir, DI can still shade the receiver
        check_final(plane, true, false);
    }
    check_final(0u, false, true, 1.f, {});
    check_final(0u, false, true, .5f, {});
    check_final(3u, false, true, 1.f, {2,0,0,0});
    check_final(3u, false, true, 1.f, {0,-2,0,0});
    check_final(3u, false, true, 1.f, {0,0,1e-30f,0});
    std::cout << "PASS shared ReBLUR plane selection, lobe factors, hit distance and bypass\n";
}
'''
    compile_run(program.replace('__HELPERS__', helpers).replace('__STORAGE__', storage)
                .replace('__FINAL__', final).replace('__CONSTANTS__', constants)
                .replace('__COMPOSE_PARAMS__', compose_params).replace('__COMPOSE__', compose),
                'shared-reblur-signals')


if __name__ == '__main__':
    try:
        test_shared_reblur_settings()
        test_shared_reblur_signals()
    except SkipTest as reason:
        print(reason)
        raise SystemExit(77)
