"""Execute production ReSTIR DI sample/PDF helpers in a standalone CPU shim.

These fixtures verify the new importance contract. The previous uniform sampler
with its uniform PDF is valid; it does not satisfy this new conditional-PDF input.
No engine build, GPU, scene mutation or simulated convergence is involved.
"""
from functools import lru_cache
from pathlib import Path
import shutil
import subprocess

import pytest
from _restir_cpu import light_point_evaluation

ROOT = next(p for p in Path(__file__).resolve().parents if (p/'src/vision').is_dir())
COMMON = ROOT/'src/vision/render_core/integrator/restir/di/common.h'
TEMP = ROOT/'.workspace/tmp/gi-di-fix-20261115/production-helper-tests'


def definition(source, signature):
    start = source.index(signature)
    begin = source.index('{', start)
    depth, end = 1, begin+1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


SHIM = r'''
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
using uint=std::uint32_t;using Uint=uint;using Float=float;using Bool=bool;
#define $if if
#define $else else
struct Float2{float x{},y{};};
struct Float3{float x{},y{},z{};};
Float3 make_float3(float v){return{v,v,v};}
Float3 make_float3(float x,float y,float z){return{x,y,z};}
Float3 operator-(Float3 a,Float3 b){return{a.x-b.x,a.y-b.y,a.z-b.z};}
Float3 operator/(Float3 a,float b){return{a.x/b,a.y/b,a.z/b};}
Float2 operator*(Float2 a,float b){return{a.x*b,a.y*b};}
Float2 operator+(Float2 a,float b){return{a.x+b,a.y+b};}
Float2 operator/(Float2 a,float b){return{a.x/b,a.y/b};}
Float2 floor(Float2 a){return{std::floor(a.x),std::floor(a.y)};}
Float2 saturate(Float2 a){return{std::clamp(a.x,0.f,1.f),std::clamp(a.y,0.f,1.f)};}
float dot(Float3 a,Float3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
float length(Float3 a){return std::sqrt(dot(a,a));}
float uniform_sphere_PDF(){return 1.f/(4.f*3.14159265358979323846f);}
constexpr uint InvalidUI32=0xffffffffu;
namespace vision{float PDF_wi(float p,Float3 n,Float3 delta){return p*dot(delta,delta)/std::abs(dot(n,delta)/length(delta));}}
constexpr uint two_sided_emission=2u;
struct Uint4 {uint x,y,z,w;};
struct LightContext {
    bool has_environment{true};
    uint environment_index{5u};
    bool has_two_sided_emitters{};
    struct {Uint4 read(uint,bool)const{return {};}} light_primitives;
};
struct Context : LightContext {};
struct LightEvalContext{Float3 pos{},ng{};float PDF_pos{};};
struct Surface{Float3 position{};};
bool finite(float x){return std::isfinite(x);}
__CANONICAL__
__EVALUATE__
void require(bool okay,const char*message){if(!okay)throw std::runtime_error(message);}
void near(float actual,float expected,const char*message){
 if(!std::isfinite(actual)||std::abs(actual-expected)>2e-5f*std::max(1.f,std::abs(expected))){
  std::cerr<<message<<": actual="<<actual<<" expected="<<expected<<'\n';throw std::runtime_error(message);}}
void pdf_test(){
 Context ctx;Surface receiver{{-5.f,2.f,9.f}};Float3 emission{1.f,2.f,3.f};
 for(float pdf:{.000001f,.01f,.37f,2.f,1000.f}){
  LightEvalContext point{{.6f,.8f,0.f},{},pdf};
  auto sample=evaluate_light_point(ctx,5u,emission,point,receiver);
  near(sample.pdf,pdf,"environment conditional PDF must come from resolved point");
  near(sample.radiance.x,emission.x/pdf,"environment radiance divided by conditional PDF once");
  near(sample.radiance.y,emission.y/pdf,"environment green conditional estimator");
  near(sample.direction.x,.6f,"stored environment direction is receiver independent");
 }
 for(float pdf:{0.f,-1.f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}){
  LightEvalContext point{{1,0,0},{},pdf};
  auto sample=evaluate_light_point(ctx,5u,emission,point,receiver);
  require(sample.pdf==0&&sample.distance==0&&sample.radiance.x==0,"invalid environment density must not divide or trace");
 }
 // This control locks down the original area-light geometry conversion.
 Surface origin;LightEvalContext area{{0,0,2},{0,0,-1},.25f};
 auto a=evaluate_light_point(ctx,2u,emission,area,origin);
 near(a.pdf,1.f,"area PDF conversion unchanged");near(a.radiance.z,3.f,"area radiance unchanged");
 // Verify the two-stage path for a non-unit area density and an invalid sample.
 area.PDF_pos=.125f;
 auto dim=evaluate_light_point(ctx,2u,emission,area,origin);
 near(dim.pdf,.5f,"area density converted once without selector probability");
 near(dim.radiance.z,6.f,"area contribution divided by conditional PDF once");
 area.PDF_pos=0.f;
 auto invalid=evaluate_light_point(ctx,2u,emission,area,origin);
 require(invalid.pdf==0.f&&invalid.distance==0.f&&invalid.radiance.x==0.f,"zero area density must not contribute");
 std::cout<<"PASS actual production conditional PDF, invalid density and area controls\n";
}
__CANONICAL_TEST__
int main(int argc,char**argv){try{__MAIN__return 0;}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
'''


@lru_cache(None)
def executable(canonical=False):
    source = COMMON.read_text(encoding='utf-8-sig')
    evaluate = light_point_evaluation(source)
    # Reuse the exact production distant endpoint constant.
    start = source.index('inline constexpr float environment_ray_distance')
    constant = source[start:source.index(';',start)+1]
    program = SHIM.replace('__EVALUATE__',constant+'\n'+evaluate)
    if canonical:
        implementation = definition(source,'[[nodiscard]] inline Float2 canonical_environment_uv(')
        fixture = r'''
void canonical_test(){
 for(uint i=0;i<65536u;++i){
  float u=float(i)/65535.f;auto once=canonical_environment_uv({u,1.f-u});
  auto twice=canonical_environment_uv(once);
  require(once.x==twice.x&&once.y==twice.y,"UV16 canonicalization must be idempotent");
  near(once.x,u,"canonical UV is same16bit reservoir coordinate");
 }
 auto edge=canonical_environment_uv({-1.f,2.f});near(edge.x,0,"lower clamp");near(edge.y,1,"upper clamp");
 auto u=canonical_environment_uv({.1234567f,.9876543f});
 require(std::uint32_t(u.x*65535.f+.5f)==std::uint32_t(.1234567f*65535.f+.5f),"same packing as reservoir");
 std::cout<<"PASS actual production UV16 canonicalization for65536 coordinates\n";
}'''
        program=program.replace('__CANONICAL__',implementation).replace('__CANONICAL_TEST__',fixture).replace('__MAIN__','canonical_test();')
    else:
        program=program.replace('__CANONICAL__','').replace('__CANONICAL_TEST__','').replace('__MAIN__','pdf_test();')
    compiler=shutil.which('g++')
    if not compiler: pytest.skip('g++ required for standalone CPU production-helper fixture')
    TEMP.mkdir(parents=True,exist_ok=True)
    suffix='canonical' if canonical else 'pdf'
    path,binary=TEMP/f'{suffix}.cpp',TEMP/f'{suffix}.exe'
    path.write_text(program,encoding='utf8')
    result=subprocess.run([compiler,'-std=c++20','-O2',str(path),'-o',str(binary)],text=True,capture_output=True)
    assert result.returncode==0,result.stdout+result.stderr
    return binary


def run(canonical=False):
    result=subprocess.run([str(executable(canonical))],text=True,capture_output=True)
    assert result.returncode==0,result.stdout+result.stderr


def test_production_environment_sample_consumes_conditional_pdf():
    run()


def test_resolved_light_preserves_environment_density_and_reprojects_area_pdf():
    from _restir_cpu import compile_run
    source = COMMON.read_text(encoding='utf-8-sig')
    start = source.index('inline constexpr float environment_ray_distance')
    constant = source[start:source.index(';', start)+1]
    geometry = r'''
struct float4 {float x,y,z,w;Float3 xyz()const{return{x,y,z};}};
__GEOMETRY__
static_assert(sizeof(LightTriangleGeometry)==64);
using LightTriangleGeometryVar=LightTriangleGeometry;
struct Context : LightContext {
    struct {LightTriangleGeometry value{};LightTriangleGeometry read(uint,bool)const{return value;}} light_geometry;
};
'''
    geometry = geometry.replace('__GEOMETRY__', definition(source, 'struct LightTriangleGeometry {')+';')
    program = SHIM.replace('struct Context : LightContext {};', geometry)
    mocks = r'''
Float2 select(bool flag,Float2 a,Float2 b){return flag?a:b;}
Float2 make_float2(float x,float y){return{x,y};}
Float2 operator-(float x,Float2 v){return{x-v.x,x-v.y};}
Float3 environment_direction(Float2 uv){return{uv.x,uv.y,0};}
template<class T>T triangle_lerp(Float2 b,T p,T q,T r){
    auto f=[&](float x,float y,float z){return b.x*x+b.y*y+(1-b.x-b.y)*z;};
    return{f(p.x,q.x,r.x),f(p.y,q.y,r.y),f(p.z,q.z,r.z)};
}
struct Toolkit {
    static Toolkit geometry(){return {};}
    LightEvalContext compute_light_eval_context(uint,uint,Float2)const{
        throw std::runtime_error("unexpected geometry fallback");
    }
};
Float3 light_emission(const Context&,uint index,const LightTriangleGeometryVar& tri,LightEvalContext& point){
    if(index==5u)point.PDF_pos=.5f;
    return tri.emission_pdf.xyz();
}
'''
    fixture = r'''
void resolved_test(){
    Context ctx;
    auto& tri=ctx.light_geometry.value;
    tri={{0,0,2,0},{4,0,2,0},{0,8,2,-1},{1,2,3,.25f}};
    const auto sky=resolve_light(ctx,5u,{.6f,.8f});
    auto a=evaluate_light_point(ctx,5u,sky.emission,sky.point,Surface{});
    require(a.direction.x==.6f && a.pdf==.5f && a.radiance.z==6.f,"keep resolved sky PDF");
    const auto area=resolve_light(ctx,2u,{});
    auto b=evaluate_light_point(ctx,2u,area.emission,area.point,Surface{});
    auto c=evaluate_light_point(ctx,2u,area.emission,area.point,Surface{{0,0,1}});
    require(b.pdf==1.f && b.radiance.z==3.f && c.pdf==.25f && c.radiance.z==12.f,
            "each receiver needs its own solid-angle density");
    ctx.has_environment=false;
    ctx.environment_index=InvalidUI32;
    const auto dark=resolve_light(ctx,2u,{});
    auto d=evaluate_light_point(ctx,2u,dark.emission,dark.point,Surface{});
    require(d.pdf==b.pdf && d.radiance.z==b.radiance.z && !d.infinite,
            "disabling the sky must preserve the finite emitter");
    tri.p0_nx.w=.25f;
    tri.p1_ny.w=-.5f;
    auto p=resolve_light(ctx,2u,{.25f,.5f}).point;
    require(p.pos.x==1.f && p.pos.y==4.f && p.pos.z==2.f &&
            p.ng.x==.25f && p.ng.y==-.5f && p.ng.z==-1.f,"packed vertices and normal components");
    tri.p0_nx={.6f,.8f,0,0};
    tri.emission_pdf.w=-1.f;
    auto sun=resolve_light(ctx,2u,{.5f,.5f}).point;
    require(sun.PDF_pos==-1.f && sun.pos.x==.6f && sun.pos.y==.8f,"preserve delta direction and marker");
    std::cout<<"PASS shared DI light resolution and per-receiver target inputs\n";
}
'''
    helpers = [definition(source,'struct ResolvedLight {')+';',
               definition(source,'[[nodiscard]] inline LightEvalContext cached_area_point('),
               definition(source,'[[nodiscard]] inline LightEvalContext load_light_point('),
               definition(source,'[[nodiscard]] inline ResolvedLight resolve_light('),
               light_point_evaluation(source)]
    program = program.replace('__CANONICAL__',mocks).replace('__EVALUATE__',constant+'\n'+'\n'.join(helpers))
    compile_run(program.replace('__CANONICAL_TEST__',fixture).replace('__MAIN__','resolved_test();'),
                'restir-di-resolved-light')


def test_production_directional_sample_uses_discrete_mass_and_infinite_shadow():
    source=COMMON.read_text(encoding='utf-8-sig')
    start=source.index('inline constexpr float environment_ray_distance')
    constant=source[start:source.index(';',start)+1]
    fixture=r'''
void directional_test(){
 Context ctx;Float3 emission{2.f,3.f,5.f};
 // -1 is the framework's delta-direction marker, never a solid-angle PDF.
 LightEvalContext point{{.6f,.8f,0.f},{},-1.f};
 for(Float3 receiver:{Float3{0,0,0},Float3{-1000,700,21}}){
  auto sample=evaluate_light_point(ctx,2u,emission,point,Surface{receiver});
  require(sample.delta&&sample.infinite,"directional sample must use the discrete infinite-light measure");
  near(sample.pdf,1.f,"one direction has unit conditional discrete mass");
  near(sample.direction.x,.6f,"sun direction must not depend on receiver position");
  near(sample.direction.y,.8f,"sun direction is not spherical UV quantized");
  near(sample.radiance.x,2.f,"sun irradiance must not acquire4pi or inverse-square falloff");
  near(sample.radiance.z,5.f,"directional spectrum retained");
  near(sample.distance,environment_ray_distance,"directional samples use infinite visibility");
 }
 // Continuous background directions must not reinterpret invalid PDFs as a sun.
 auto background=evaluate_light_point(ctx,ctx.environment_index,emission,point,Surface{});
 require(!background.delta&&background.pdf==0.f,"negative continuous environment density remains invalid");
 std::cout<<"PASS actual production directional measure, receiver invariance and continuous controls\n";
}'''
    program=SHIM.replace('__CANONICAL__','').replace('__EVALUATE__',constant+'\n'+light_point_evaluation(source))
    program=program.replace('__CANONICAL_TEST__',fixture).replace('__MAIN__','directional_test();')
    _run_directional_fixture(program,'directional')


def _run_directional_fixture(program,name):
    compiler=shutil.which('g++')
    if not compiler: pytest.skip('g++ required for standalone CPU production-helper fixture')
    directory=ROOT/'.workspace/tmp/dragon-gi-directional-20261118/tests'
    directory.mkdir(parents=True,exist_ok=True)
    source,binary=directory/f'{name}.cpp',directory/f'{name}.exe'
    source.write_text(program,encoding='utf-8')
    compiled=subprocess.run([compiler,'-std=c++20','-O2',str(source),'-o',str(binary)],text=True,capture_output=True)
    assert compiled.returncode==0,compiled.stdout+compiled.stderr
    result=subprocess.run([str(binary)],text=True,capture_output=True)
    assert result.returncode==0,result.stdout+result.stderr


def test_directional_mis_excludes_continuous_bsdf_density():
    candidates=COMMON.with_name('candidates.h').read_text(encoding='utf-8-sig')
    mixture=definition(candidates,'[[nodiscard]] inline Float initial_mixture_pdf(')
    assert 'const Bool &delta' in mixture, 'Delta light proposals must exclude continuous BSDF density'
    constants='\n'.join(line for line in candidates.splitlines() if line.startswith('inline constexpr uint initial_'))
    program=r'''
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
using Float=float;using Bool=bool;using uint=unsigned;using std::max;
template<class T>T select(bool c,T a,T b){return c?a:b;}
__CONSTANTS__
__MIXTURE__
int main(){
 for(float mass:{.1f,.5f,1.f})for(float bsdf_pdf:{0.f,.01f,1000.f}){
  float p=initial_mixture_pdf(mass,bsdf_pdf,1.f,true);
  float expected=10.f*mass/11.f;
  if(std::abs(p-expected)>1e-6f)throw std::runtime_error("continuous BSDF density biased a delta proposal");
  float lambert=2.f*.8f/3.14159265358979323846f;
  if(std::abs((10.f/11.f)*mass*lambert/p-lambert)>1e-6f)
   throw std::runtime_error("10-light/1-BSDF directional estimator changed irradiance");
  float continuous=initial_mixture_pdf(mass,bsdf_pdf,.37f);
  if(std::abs(continuous-(10.f*mass+bsdf_pdf/.37f)/11.f)>1e-5f)
   throw std::runtime_error("continuous proposal control changed");
 }
 std::cout<<"PASS production discrete MIS estimator and continuous controls\n";
}'''
    _run_directional_fixture(program.replace('__CONSTANTS__',constants).replace('__MIXTURE__',mixture),'directional-mis')


def test_production_environment_uv16_is_canonical_before_target():
    run(True)


def test_production_delta_environment_keeps_legacy_uv_without_hdr_warp():
    source=COMMON.read_text(encoding='utf-8-sig')
    begin=source.index('inline constexpr float environment_ray_distance')
    constant=source[begin:source.index(';',begin)+1]
    helper='\n'.join(definition(source,marker) for marker in (
        '[[nodiscard]] inline Float2 environment_uv(',
        '[[nodiscard]] inline Float2 canonical_environment_uv(',
        '[[nodiscard]] inline Float2 sample_environment_uv('))
    mocks=r'''
constexpr float Pi=3.14159265358979323846f;
using std::clamp;using std::atan2;
Float2 make_float2(float x,float y){return{x,y};}
Float3 normalize(Float3 v){return v/length(v);}
template<class T>T select(bool c,T a,T b){return c?a:b;}
enum class LightType{DeltaDirection};
struct LightSampleContext{Float3 pos{};};
struct Environment{
 bool delta{};mutable uint samples{},contexts{};
 bool match(LightType)const{return delta;}
 Float2 sample_only(Float2 u)const{++samples;if(delta)throw std::runtime_error("delta entered HDR CDF");return u;}
 LightEvalContext compute_light_eval_context(const LightSampleContext&,Float2)const{++contexts;return{{1,0,0},{},0};}
};
struct MockLightSampler{
 Environment env;uint dispatches{};bool bound{true};
 const Environment*env_light()const{return bound?&env:nullptr;}
 template<class F>void dispatch_environment(F f){++dispatches;f(&env);}
};
struct Renderer{MockLightSampler lights;MockLightSampler*light_sampler(){return &lights;}};
struct Toolkit{static Renderer&renderer(){static Renderer value;return value;}};
'''
    fixture=r'''
void delta_test(){
 auto&lights=Toolkit::renderer().lights;lights.bound=false;
 Float2 random{.1234567f,.9876543f};auto absent=sample_environment_uv(random);
 require(absent.x==random.x&&absent.y==random.y&&lights.dispatches==0,"absent sky cannot dispatch an HDR warp");
 lights.bound=true;lights.env.delta=true;
 auto unchanged=sample_environment_uv(random);
 require(unchanged.x==random.x&&unchanged.y==random.y,"delta keeps original uncanonicalized world UV");
 require(lights.dispatches==0&&lights.env.samples==0&&lights.env.contexts==0,"delta bypasses unsupported HDR warp");
 lights.env.delta=false;auto sampled=sample_environment_uv(random);
 auto expected=canonical_environment_uv({.5f,0.f});
 near(sampled.x,expected.x,"continuous environment uses canonical sampled world direction");
 near(sampled.y,expected.y,"continuous azimuth uses sampled world direction");
 require(lights.dispatches==1&&lights.env.samples==1&&lights.env.contexts==1,"one public direction-only HDR warp");
 std::cout<<"PASS actual production delta bypass and continuous HDR warp boundary\n";
}'''
    program=SHIM.replace('__CANONICAL__',mocks+'\n'+helper).replace('__EVALUATE__',constant+'\n'+light_point_evaluation(source))
    program=program.replace('__CANONICAL_TEST__',fixture).replace('__MAIN__','delta_test();')
    compiler=shutil.which('g++')
    if not compiler:pytest.skip('g++ required for standalone CPU production-helper fixture')
    TEMP.mkdir(parents=True,exist_ok=True)
    path,binary=TEMP/'delta.cpp',TEMP/'delta.exe'
    path.write_text(program,encoding='utf8')
    compiled=subprocess.run([compiler,'-std=c++20','-O2',str(path),'-o',str(binary)],text=True,capture_output=True)
    assert compiled.returncode==0,compiled.stdout+compiled.stderr
    result=subprocess.run([str(binary)],text=True,capture_output=True)
    assert result.returncode==0,result.stdout+result.stderr


def test_independent_glossy_draw_requires_one_supported_reflection_and_a_diffuse_base():
    compiler = shutil.which('g++')
    if not compiler:
        pytest.skip('g++ required for standalone CPU production-helper fixture')
    helper = definition((COMMON.parent/'brdf.h').read_text(encoding='utf-8-sig'),
                        'static const WeightedLobe *single_glossy_layer')
    program = r'''
#include <cassert>
#include <vector>
struct Lobe {
    virtual bool prepared_reflection_pdf() const { return false; }
};
struct DiffuseLobe : Lobe {};
struct Glossy : Lobe {
    bool prepared_reflection_pdf() const override { return true; }
};
struct WeightedLobe {
    const Lobe *value;
    const Lobe *get() const { return value; }
    const Lobe *operator->() const { return value; }
};
struct LobeSet {
    std::vector<WeightedLobe> layers;
    void for_each(auto visit) const { for (const auto &l : layers) visit(l); }
};
''' + helper + r'''
int main() {
    DiffuseLobe base;
    Glossy gloss;
    Lobe other;
    LobeSet mix{{{&base},{&gloss}}};
    assert(single_glossy_layer(mix)==&mix.layers[1]);
    assert(!single_glossy_layer(LobeSet{{{&base}}}));
    assert(!single_glossy_layer(LobeSet{{{&gloss}}}));
    assert(!single_glossy_layer(LobeSet{{{&base},{&other}}}));
    mix.layers.push_back({&gloss});
    assert(!single_glossy_layer(mix));
    mix.layers[2]={&other};
    assert(!single_glossy_layer(mix));
}
'''
    TEMP.mkdir(parents=True, exist_ok=True)
    path, binary = TEMP/'single_glossy.cpp', TEMP/'single_glossy.exe'
    path.write_text(program, encoding='utf8')
    subprocess.run([compiler, '-std=c++20', '-O2', str(path), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
