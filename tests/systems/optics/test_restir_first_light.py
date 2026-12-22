"""Execute production first-light support and ownership in a scalar CPU shim."""
import subprocess

import pytest

from _restir_cpu import ROOT, body, compile_program

RESTIR_DI = ROOT/'src/vision/render_core/integrator/restir/di'
POLICY = ROOT/'src/vision/base/scattering/gi_ideal_glass.h'


def definition(source, signature):
    return ''.join(body(source, signature))


SHIM = r'''
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
using Float=float; using Bool=bool; using Uint=unsigned; using uint=unsigned;
#define $if if
#define $else else
struct Float3{float x{},y{},z{};};
Float3 operator*(Float3 a,Float3 b){return{a.x*b.x,a.y*b.y,a.z*b.z};}
float dot(Float3 a,Float3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
float luminance(Float3 v){return .2126f*v.x+.7152f*v.y+.0722f*v.z;}
bool finite(float x){return std::isfinite(x);}
struct BxDFFlag{static constexpr uint Specular=32;static bool is_specular(uint f){return f&Specular;}};
enum MaterialEvalMode{F=1,PDF=2,All=3};
struct Spectrum{Float3 value;Float3 vec3()const{return value;}};
struct ScatterEval{Spectrum f;float density;float pdf()const{return density;}};
struct Frame{Float3 normal()const{return{0,0,1};}};
struct MaterialEvaluator{
 uint bits=16;uint flag()const{return bits;}Frame shading_frame()const{return{};}
 ScatterEval evaluate(Float3,Float3,MaterialEvalMode)const{return{{{2,2,2}},.25f};}
};
struct TriangleSample{Float3 direction;Float3 radiance{3,3,3};float pdf=1;float distance=1;};
constexpr float ray_epsilon=.001f;
template<class T>T select(bool b,T a,T c){return b?a:c;}
namespace ocarina{using ::select;}
__DEFINITIONS__
enum MISMode{EBoth=0,ELight=1,EBSDF=2};
struct Corrector{MISMode mis_mode_=EBoth; __CORRECTOR__};
void require(bool condition,const char*message){if(!condition)throw std::runtime_error(message);}
void near(float got,float want,const char*message){require(std::abs(got-want)<1e-6f,message);}
void support(){
 MaterialEvaluator bsdf;
 for(float wo:{-.7f,.7f})for(float wi:{-.4f,.4f}){
  TriangleSample light{{0,0,wi}};
  require(reflection_supported(bsdf,{0,0,wo},light.direction)==(wo*wi>0),"DI support must admit both reflection sides and reject transmission");
 }
 bsdf.bits=32;TriangleSample light{{0,0,1}};
 require(!reflection_supported(bsdf,{0,0,1},light.direction),"true discrete reflection must stay PT-owned");
}
void targets(){
 MaterialEvaluator bsdf;
 for(float wo:{-.7f,.7f})for(float wi:{-.4f,.4f}){
  TriangleSample light{{0,0,wi}};
  near(target_at(light,bsdf,{0,0,wo}),wo*wi>0?6.f:0.f,"reuse target must be reflection-only in either orientation");
 }
 bsdf.bits=32;TriangleSample light{{0,0,1}};
 near(target_at(light,bsdf,{0,0,1}),0,"discrete reflection is not estimated again by DI");
}
void ownership(){
 for(bool t:{false,true})for(bool covered:{false,true})for(uint bounce:{0u,1u,2u,3u}){
  bool want=bounce==0||(bounce==1&&covered&&!t);
  require(gi_camera_emission_owned_by_di(t,covered,bounce)==want,"first transmission and uncovered reflection must remain PT-owned");
  float expected=bounce==1&&!want?1.f:.375f;
  near(gi_camera_emission_bsdf_weight(.375f,t,covered,bounce),expected,"unique first-light BSDF technique must have MIS one; later MIS unchanged");
 }
}
void prefix(){
 for(bool ideal:{false,true})for(uint depth:{1u,2u,3u,4u})for(uint branch:{5u,6u})for(bool covered:{false,true}){
  bool want=ideal&&(depth>2||(depth==2&&(branch==5||!covered)));
  require(gi_prefix_stable_emission_allowed(ideal,depth,branch,covered)==want,"Build must own first transmission or uncovered delta reflection");
 }
}
void corrector(){
 Corrector c;
 for(uint b:{0u,1u,2u,3u}){
  near(c.correct_bsdf_weight(1.f,b),1.f,"Both mode must preserve unique-technique MIS one");
  near(c.correct_bsdf_weight(.375f,b),.375f,"Both mode must preserve existing reflection/later MIS");
 }
}
int main(int argc,char**argv){try{std::string mode=argv[1];
 if(mode=="support")support();else if(mode=="targets")targets();else if(mode=="ownership")ownership();else if(mode=="corrector")corrector();else prefix();
 std::cout<<"PASS production "<<mode<<'\n';return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
'''


@pytest.fixture(scope="module")
def first_light_binary(tmp_path_factory):
    brdf = (RESTIR_DI / 'brdf.h').read_text(encoding='utf-8-sig')
    reuse = (RESTIR_DI / 'reuse.h').read_text(encoding='utf-8-sig')
    policy = POLICY.read_text(encoding='utf-8-sig')
    parts = [
        definition(brdf, '[[nodiscard]] inline Float target_weight('),
        definition(brdf, '[[nodiscard]] inline Bool reflection_supported('),
        definition(brdf, '[[nodiscard]] inline Float reflection_target_weight('),
        definition(reuse, '[[nodiscard]] inline Float target_at('),
        definition(policy, '[[nodiscard]] inline Bool gi_camera_emission_owned_by_di('),
        definition(policy, '[[nodiscard]] inline Float gi_camera_emission_bsdf_weight('),
        definition(policy, '[[nodiscard]] inline Bool gi_prefix_stable_emission_allowed('),
    ]
    corrector=(ROOT/'src/vision/base/integral/integrator.h').read_text(encoding='utf-8-sig')
    program=SHIM.replace('__DEFINITIONS__','\n'.join(parts)).replace('__CORRECTOR__',
        definition(corrector,'[[nodiscard]] Float correct_bsdf_weight('))
    directory = tmp_path_factory.mktemp("restir-first-light")
    source, binary = directory / 'first_light.cpp', directory / 'first_light.exe'
    source.write_text(program, encoding='utf-8')
    compile_program(source, binary)
    return binary


@pytest.mark.parametrize('mode',['support','targets','ownership','prefix','corrector'])
def test_production_first_light(first_light_binary, mode):
    result=subprocess.run([str(first_light_binary), mode],text=True,capture_output=True)
    assert result.returncode==0,result.stdout+result.stderr
    assert result.stdout.strip() == f'PASS production {mode}'
