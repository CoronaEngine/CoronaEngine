"""Execute the shared Li single-light sampling and visibility routes in a scalar shim."""
from _restir_cpu import ROOT, balanced, compile_run


def route(source, marker):
    point = source.index(marker)
    start = source.rindex('if (hc.restir_shadow_connections)', 0, point)
    end = balanced(source, start)
    assert source[end:].lstrip().startswith('else')
    end = balanced(source, end)
    return source[start:end]


def test_shared_nee_samples_and_traces_one_light():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    start = source.index('light_sample = light_sampler->sample_wi(')
    sample = source[start:source.index(';', start) + 1]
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
struct HitContext { bool restir_shadow_connections; };
struct Wavelengths {};
struct Sampler { float light_z; bool infinite; unsigned typed{}, ordinary{}; };
struct LightSampler {
    LightSample sample_wi(Interaction, Sampler &s, Wavelengths, Bool *infinite) const {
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
void run(bool gi, bool infinite, float light_z, bool use_media) {
    HitContext hc{gi};
    LightSampler lights;
    auto light_sampler = &lights;
    Interaction it;
    Sampler sampler{light_z, infinite};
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
                for (bool media : {false, true}) run(gi, infinite, light_z, media);
    std::cout << "PASS shared 1x1 ordinary and GI shadow routes\n";
}
"""
    compile_run(program.replace('__SAMPLE__', sample).replace('__SHADOW__', shadow), 'gi-shadow-routes')


def test_gi_primary_nee_preserves_draws_without_light_lookup():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    gate = source.index('const bool skip_blocked_eval =')
    start = source.index('if (!cost_skip_nee && reflection_only_direct')
    end = source.index('comment("sample bsdf")', start)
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
void run(bool gi, unsigned bounces, bool use_media, bool cost_skip_nee, bool signals) {
    struct Capture { bool on_signal; } capture{signals};
    struct { bool restir_direct_split, Ld, restir_shadow_connections; Capture *path_capture; }
        hc{gi,true,gi,gi ? &capture : nullptr};
    bool reflection_only_direct=gi, occluded=false;
    struct { float pos=0, ng=1; } it;
    struct { float p_light=0; } light_sample;
    __GATE__
    if (skip_blocked_eval!=(gi && !use_media && !signals))
        throw std::runtime_error("wrong visibility optimization mode");
    Sampler draws;
    auto sampler=&draws;
    unsigned samples=0, shadows=0;
    auto sample_light=[&] { ++samples; sampler->next_1d(); sampler->next_2d(); };
    auto trace_shadow=[&] { ++shadows; };
    __ROUTE__
    bool skip=gi && bounces==0 && !use_media && !cost_skip_nee;
    if (skip && signals && light_sample.p_light==it.pos)
        throw std::runtime_error("zero light direction at the origin");
    if (draws.calls!="12" || samples!=!skip || shadows!=(!skip && !cost_skip_nee) || occluded!=skip)
        throw std::runtime_error("unexpected light draw, lookup or visibility query");
}
int main(){
    for (bool gi:{true,false}) for (bool media:{true,false})
        for (bool diagnostic:{true,false}) for (unsigned bounce:{0u,1u,2u})
            for (bool signals:{true,false}) run(gi,bounce,media,diagnostic,signals);
    std::cout<<"PASS primary GI light sampling dimensions and secondary visibility\n";
}
"""
    compile_run(program.replace('__GATE__', source[gate:source.index(';',gate)+1])
                .replace('__ROUTE__', source[start:end]), 'gi-primary-nee')


def test_blocked_gi_light_still_samples_continuation():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    guard = source.index('Bool gi_evaluate_direct_light(')
    start = source.index('auto scatter_eval = [&]')
    end = source.index('Bool is_delta_light', start)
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
