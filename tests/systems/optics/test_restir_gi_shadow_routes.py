"""Execute the shared Li single-light sampling and visibility routes in a scalar shim."""
from _restir_cpu import ROOT, balanced, body, compile_run


def route(source, marker):
    point = source.index(marker)
    start = source.rindex('if (hc.restir_shadow_connections)', 0, point)
    end = balanced(source, start)
    assert source[end:].lstrip().startswith('else')
    end = balanced(source, end)
    return source[start:end]


def test_shared_nee_samples_and_traces_one_light():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    call = source.index('light_sample = light_sampler->sample_wi(')
    start = source.rindex('LightSampleContext light_context', 0, call)
    sample = source[start:source.index(';', call) + 1]
    shadow = route(source, 'shadow_ray.ray = restir_shadow::visibility_ray(')
    program = r"""
#include <cmath>
#include <iostream>
#include <optional>
#include <stdexcept>
using Bool = bool;
struct Float3 { float x{}, y{}, z{}; };
Float3 operator-(Float3 a, Float3 b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
Float3 normalize(Float3 v) {
    float d = std::sqrt(v.x*v.x + v.y*v.y + v.z*v.z);
    return {v.x/d, v.y/d, v.z/d};
}
struct Ray { int kind{}; bool infinite{}; };
struct RayState { Ray ray{}; int medium{-1}; };
struct Interaction {
    Float3 pos{};
    RayState spawn_ray_state(Float3 d) const { return {{}, d.z > 0 ? 9 : 7}; }
};
struct LightSample { Float3 p_light{}; };
struct Capture { const unsigned *area_point{}; };
struct HitContext { bool restir_shadow_connections; Capture *path_capture{}; };
struct LightSampleContext { Interaction receiver; const unsigned *area_point{}; };
struct Wavelengths {};
struct Sampler { float light_z; bool infinite; const unsigned *expected; unsigned typed{}, ordinary{}; };
struct LightSampler {
    LightSample sample_wi(LightSampleContext ctx, Sampler &s, Wavelengths, Bool *infinite) const {
        if (ctx.area_point != s.expected) throw std::runtime_error("wrong area geometry callback");
        if (infinite) { ++s.typed; *infinite = s.infinite; }
        else ++s.ordinary;
        return {{0, 0, s.light_z}};
    }
};
struct Geometry {
    unsigned ordinary{}, typed{};
    bool occluded(Interaction it, Float3 target, RayState *state) {
        ++ordinary;
        *state = it.spawn_ray_state(target-it.pos);
        state->ray = {10, false};
        return false;
    }
    bool trace_occlusion(Ray ray) {
        ++typed;
        if (ray.kind != 30) throw std::runtime_error("GI traced the wrong shadow ray");
        return true;
    }
};
namespace restir_shadow {
Ray visibility_ray(Interaction, Float3, Bool infinite) { return {30, infinite}; }
}
void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
void run(bool gi, bool infinite, float light_z, bool use_media, bool shared) {
    const unsigned token = 7u;
    Capture capture{shared ? &token : nullptr};
    HitContext hc{gi, gi ? &capture : nullptr};
    LightSampler lights;
    auto light_sampler = &lights;
    Interaction it;
    Sampler sampler{light_z, infinite, gi && shared ? &token : nullptr};
    Wavelengths swl;
    LightSample light_sample;
    std::optional<Bool> light_sample_infinite;
    if (gi) light_sample_infinite.emplace(false);
    __SAMPLE__
    Geometry geometry;
    RayState shadow_ray;
    Bool occluded = false;
    __SHADOW__
    if (!gi || use_media)
        check(shadow_ray.medium == (light_z > 0 ? 9 : 7), "transmittance must receive the selected medium");
    else check(shadow_ray.medium == -1, "a vacuum GI connection needs only a visibility ray");
    if (gi) {
        check(sampler.typed == 1 && sampler.ordinary == 0 && geometry.typed == 1 && geometry.ordinary == 0,
              "GI must sample one typed light and trace it once");
        check(occluded && shadow_ray.ray.kind == 30 && shadow_ray.ray.infinite == infinite,
              "GI shadow must retain the sampled light's finite or infinite endpoint");
    } else {
        check(sampler.ordinary == 1 && sampler.typed == 0 && geometry.ordinary == 1 && geometry.typed == 0,
              "ordinary PT must keep its single light sample and visibility call");
        check(!occluded && shadow_ray.ray.kind == 10, "ordinary PT shadow ray must be retained");
    }
}
int main() {
    for (bool gi : {false, true})
        for (bool infinite : {false, true})
            for (float light_z : {-1000.f, 1000.f})
                for (bool media : {false, true})
                    for (bool shared : {false, true}) run(gi, infinite, light_z, media, shared);
    std::cout << "PASS shared 1x1 ordinary and GI shadow routes\n";
}
"""
    compile_run(program.replace('__SAMPLE__', sample).replace('__SHADOW__', shadow), 'gi-shadow-routes')


def test_gi_nee_uses_original_area_sample_with_di_geometry():
    core = ROOT / 'src/vision/render_core'
    di = core / 'integrator/restir/di'
    common = (di / 'common.h').read_text(encoding='utf-8-sig')
    direct = (di / 'restir_di.h').read_text(encoding='utf-8-sig')
    area = (core / 'light/area.cpp').read_text(encoding='utf-8-sig')
    program = r"""
#include <cassert>
#include <functional>
#include <iostream>
#include <memory>
#define $if if
#define $else else
using std::addressof;
using Uint = unsigned;
using Float = float;
struct Float2 { float x, y; };
struct Float3 { float x, y, z; };
struct float4 { float x, y, z, w; Float3 xyz() const { return {x,y,z}; } };
Float3 make_float3(float x, float y, float z) { return {x,y,z}; }
template<class T> T triangle_lerp(Float2 b, T p, T q, T r) {
    auto f = [&](float x, float y, float z) { return b.x*x + b.y*y + (1-b.x-b.y)*z; };
    return {f(p.x,q.x,r.x), f(p.y,q.y,r.y), f(p.z,q.z,r.z)};
}
struct LightEvalContext { Float3 pos{}, ng{}; float PDF_pos{}; Float2 uv{}; };
using AreaLightPoint = std::function<LightEvalContext(const Uint &, const Uint &, const Float2 &)>;
namespace restir_di {
__TRIANGLE__;
using LightTriangleGeometryVar = LightTriangleGeometry;
__CACHED__
}
struct Fixture {
    Uint instance=3, *inst_idx_=&instance, draws{};
    mutable Uint fallbacks{};
    Fixture *alias_table_=this;
    const Fixture *pipeline() const { return this; }
    const Fixture &geometry() const { return *this; }
    Uint sample_discrete(float u, float *pmf, float *remap) {
        assert(u==.875f); ++draws; *pmf=.5f; *remap=.625f; return 2u;
    }
    Float2 square_to_triangle(Float2 u) const {
        assert(u.x==.625f && u.y==.25f); return {.125f,.25f};
    }
    LightEvalContext compute_light_eval_context(Uint inst, Uint prim, Float2 bary) const {
        assert(inst==3 && prim==2); ++fallbacks;
        return {{},{},.75f,bary};
    }
    __SURFACE__
    void run(float density, bool shared) {
        struct { Uint read(Uint i, bool) { assert(i==3); return 5u; } } light_bases_;
        struct {
            float density;
            Uint reads{};
            restir_di::LightTriangleGeometry read(Uint i, bool) {
                assert(i==7); ++reads;
                return {{8,0,0,.25f},{0,8,0,-.5f},{0,0,8,-1},{3,4,5,density}};
            }
        } light_geometry_{density};
        __LOOKUP__;
        AreaLightPoint lookup=area_point;
        auto p=sample_surface({.875f,.25f}, shared ? &lookup : nullptr);
        assert(draws==1 && light_geometry_.reads==shared);
        if (shared && density>0) {
            assert(fallbacks==0 && p.pos.x==1 && p.pos.y==2 && p.pos.z==5);
            assert(p.ng.x==.25f && p.ng.y==-.5f && p.ng.z==-1 && p.PDF_pos==density*.5f);
        } else {
            assert(fallbacks==1 && p.uv.x==.125f && p.uv.y==.25f && p.PDF_pos==.375f);
        }
    }
};
int main() {
    for (float density : {.25f, 0.f, -1.f}) Fixture{}.run(density, true);
    Fixture{}.run(.25f, false);
    std::cout << "PASS shared area geometry, original barycentrics, alias PMF and PT fallback\n";
}
"""
    compile_run(program.replace('__TRIANGLE__', ''.join(body(common, 'struct LightTriangleGeometry {')))
                .replace('__CACHED__', ''.join(body(common, 'LightEvalContext cached_area_point(')))
                .replace('__SURFACE__', ''.join(body(area, 'LightEvalContext sample_surface(')))
                .replace('__LOOKUP__', ''.join(body(direct, 'auto area_point ='))), 'gi-nee-light-geometry')


def test_gi_primary_nee_preserves_draws_without_light_lookup():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    gate = source.index('const bool skip_blocked_eval =')
    start = source.index('const bool shared_gi_nee =')
    end = source.index('comment("sample bsdf")', start)
    late = source.index('if (defer_shadow) {', end)
    resolve = source.index('SampledSpectrum resolve_direct_light(')
    program = r"""
#include <iostream>
#include <stdexcept>
#include <string>
#define $if if
#define $else else
struct Sampler {
    std::string calls;
    void next_1d() { calls += '1'; }
    void next_2d() { calls += '2'; }
};
struct Spectrum {
    float value;
    Spectrum(float v=0):value(v){}
    Spectrum(int,float v):value(v){}
    Spectrum& operator*=(float s){value*=s;return *this;}
    bool is_zero() const { return value == 0; }
    Spectrum zero() const { return {0}; }
};
Spectrum *spectrum() { static Spectrum s{}; return &s; }
using SampledSpectrum=Spectrum;
using Bool=bool;
using Float=float;
struct SampledWavelengths{int dimension()const{return 1;}};
struct LightSample{
    float p_light=0;
    struct {float L=1.f,pdf=1.f;} eval;
    bool valid()const{return eval.pdf>0.f;}
};
struct ScatterEval{float f=1.f;float pdf()const{return 1.f;}bool valid()const{return true;}};
enum class MISMode { ELight, EBSDF, EBoth };
constexpr int D=0;
namespace vision {template<int>float MIS_weight(float a,float b){return a/(a+b);}}
float select(bool c,float a,float b){return c?a:b;}
__RESOLVE__
void run(bool gi, unsigned bounces, bool use_media, bool cost_skip_nee, bool signals, bool lit, bool blocked) {
    struct Capture { bool on_signal; } capture{signals};
    struct { bool restir_direct_split, Ld, restir_shadow_connections; Capture *path_capture; }
        hc{gi,true,gi,gi ? &capture : nullptr};
    bool reflection_only_direct=gi, occluded=false;
    struct { float pos=0, ng=1; } it;
    LightSample light_sample;
    light_sample.eval.L=lit ? 1.f : 0.f;
    SampledWavelengths swl;
    ScatterEval scatter;
    auto deferred_eval=&scatter;
    auto mis_mode_=MISMode::ELight;
    __GATE__
    if (skip_blocked_eval!=(gi && !use_media && !signals))
        throw std::runtime_error("wrong visibility optimization mode");
    Sampler draws;
    auto sampler=&draws;
    unsigned samples=0, shadows=0;
    auto sample_light=[&] { ++samples; sampler->next_1d(); sampler->next_2d(); };
    auto trace_shadow=[&] { ++shadows; occluded=blocked; };
    __ROUTE__
    bool skip=gi && bounces==0 && !use_media && !cost_skip_nee;
    bool late=gi && signals && !use_media && !cost_skip_nee;
    if (late && shadows) throw std::runtime_error("traced before signal evaluation");
    Spectrum Ld{lit && !occluded && !cost_skip_nee ? 1.f : 0.f};
    __LATE__
    if (Ld.value != float(lit && !skip && !blocked && !cost_skip_nee))
        throw std::runtime_error("visibility changed the direct term");
    if (skip && signals && light_sample.p_light==it.pos)
        throw std::runtime_error("zero light direction at the origin");
    if (draws.calls!="12" || samples!=!skip || shadows!=(!skip && !cost_skip_nee && (!late || lit)))
        throw std::runtime_error("unexpected light draw, lookup or visibility query");
}
int main(){
    for(float pdf:{-2.f,0.f,2.f}){
        LightSample ls;ls.eval.pdf=pdf;
        auto L=resolve_direct_light(ls,ScatterEval{},false,SampledWavelengths{},true);
        if(L.value!=(pdf<0.f ? .5f : pdf==0.f ? 0.f : 1.f/3.f))
            throw std::runtime_error("incorrect delta, invalid or MIS light weight");
    }
    for (bool gi:{true,false}) for (bool media:{true,false})
        for (bool diagnostic:{true,false}) for (unsigned bounce:{0u,1u,2u})
            for (bool signals:{true,false}) for (bool lit:{true,false}) for (bool blocked:{true,false})
                run(gi,bounce,media,diagnostic,signals,lit,blocked);
    std::cout<<"PASS primary GI light sampling dimensions and secondary visibility\n";
}
"""
    compile_run(program.replace('__GATE__', source[gate:source.index(';',gate)+1])
                .replace('__RESOLVE__', source[resolve:balanced(source, resolve)])
                .replace('__ROUTE__', source[start:end])
                .replace('__LATE__', source[late:balanced(source, late)]), 'gi-primary-nee')


def test_blocked_gi_light_still_samples_continuation():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    guard = source.index('Bool gi_evaluate_direct_light(')
    start = source.index('auto scatter_eval = [&]')
    end = source.index('return resolve_direct_light(', start)
    program = r"""
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <type_traits>
#define $if if
using Float3 = float;
using Bool = bool;
using ScatterEval = int;
namespace ocarina { using std::isnan; }
bool any(bool v) { return v; }
struct MaterialEvaluator {
    const auto &shading_frame() const { return *this; }
    float to_local(float v) const { return v; }
    int sample(float, int &draws) const { return ++draws; }
};
struct Phase : MaterialEvaluator {};
__GUARD__
template<class SF> void run(bool skip_blocked_eval, bool occluded, float wo, int expected) {
    SF sf;
    struct { float wo; } it{wo};
    int calls=0, sampler=0, ss=0, swl=0;
    auto evaluate_light=[&]{ return ++calls; };
    __EVALUATE__
    if (calls!=expected || scatter_eval!=expected || ss!=1 || sampler!=1)
        throw std::runtime_error("direct evaluation changed continuation sampling");
}
int main() {
    for (bool blocked : {false,true}) {
        run<MaterialEvaluator>(true,blocked,1.f,!blocked);
        run<MaterialEvaluator>(false,blocked,1.f,1);
        run<Phase>(true,blocked,1.f,1);
    }
    run<MaterialEvaluator>(true,false,NAN,0);
    std::cout<<"PASS only visible GI lights evaluate the material\n";
}
"""
    compile_run(program.replace('__GUARD__', source[guard:balanced(source, guard)])
                .replace('__EVALUATE__', source[start:end]), 'gi-direct-evaluation')
