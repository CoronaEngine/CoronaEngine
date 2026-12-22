"""Exercise ordinary and ReSTIR sampling through the same light dispatch."""
from pathlib import Path
import shutil
import subprocess
import pytest
from test_shadow_ray_endpoint import extract_function

ROOT=Path(__file__).resolve().parents[3]


def test_light_sampling_preserves_proposal_draws_and_classifies_in_single_dispatch():
    framework=(ROOT/'src/vision/base/illumination/lightsampler.cpp').read_text(encoding='utf-8-sig')
    helpers='\n'.join(extract_function(framework,'LightSample LightSampler::sample_wi(const '+s)
                     .replace('LightSampler::sample_wi','sample_wi',1) for s in ('SampledLight &','LightSampleContext &'))
    program=r'''
#include <functional>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>
using Uint=unsigned;using Float=float;using Bool=bool;
struct Float2{float x,y;};struct LightSampleContext{};struct SampledWavelengths{int dimension()const{return 3;}};
struct Sampler{std::vector<int>*events;unsigned draws=0;Sampler*operator->(){return this;}
 float next_1d(){events->push_back(1);++draws;return .125f;}
 Float2 next_2d(){events->push_back(2);draws+=2;return{.25f,.75f};}};
using TSampler=Sampler*;
enum LightType{Infinite=1};
struct SampledLight{Uint light_index;float PMF;};
struct LightSample{struct{float pdf;}eval;float radiance;explicit LightSample(int){}};
struct Light{
 std::vector<int>*events;Uint instance;
 bool match(LightType)const{events->push_back(7);return instance!=0;}
 LightSample sample_wi(const LightSampleContext&,Float2 u,const SampledWavelengths&)const{
  events->push_back(6);LightSample s{3};s.radiance=float(instance)+u.x+u.y;s.eval.pdf=.625f;return s;}
};
struct LightSampler{
 std::vector<int>*events;Uint selected;
 SampledLight select_light(const LightSampleContext&,float u)const{
  events->push_back(3);if(u!=.125f)throw std::runtime_error("selector changed");return{selected,.375f};}
 std::pair<Uint,Uint>extract_light_id(Uint index)const{events->push_back(4);return{9,index};}
 void dispatch_light(Uint,Uint instance,const std::function<void(const Light*)>&f)const{
  events->push_back(5);Light l{events,instance};f(&l);}
 __HELPERS__
};
void require(bool v,const char*m){if(!v)throw std::runtime_error(m);}
int main(){try{
 for(Uint selected:{0u,1u,2u}){
  std::vector<int>old_events,new_events;Sampler old_s{&old_events},new_s{&new_events};
  TSampler old_ptr=&old_s,new_ptr=&new_s;LightSampler old_l{&old_events,selected},new_l{&new_events,selected};
  LightSampleContext lsc;SampledWavelengths swl;
  auto old=old_l.sample_wi(lsc,old_ptr,swl,nullptr);bool infinite=selected==0;
  auto current=new_l.sample_wi(lsc,new_ptr,swl,&infinite);
  require(old_events==std::vector<int>{1,2,3,4,5,6},"ordinary PT must not classify lights");
  require(new_events==std::vector<int>{1,2,3,4,5,6,7},"GI must sample and classify once within one dispatch");
  require(old_s.draws==3&&new_s.draws==3,"classification must not consume extra RNG");
  require(current.radiance==old.radiance&&current.radiance==selected+1.f&&
          current.eval.pdf==old.eval.pdf&&current.eval.pdf==.375f*.625f,"sampled radiance/PDF changed");
  require(infinite==(selected!=0),"finite area, continuous environment and delta environment classification");
 }
 std::cout<<"PASS single dispatch, exact draws/proposal/PDF, finite+two infinite categories\n";return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
'''.replace('__HELPERS__',helpers)
    compiler=shutil.which('g++')
    if not compiler:pytest.skip('g++ required for production sampling fixture')
    temp=ROOT/'.workspace/tmp/restir-shadow-audit-20261115/production-tests';temp.mkdir(parents=True,exist_ok=True)
    cpp=temp/'sampling.cpp';exe=temp/'sampling.exe';cpp.write_text(program)
    built=subprocess.run([compiler,'-std=c++20','-O0',str(cpp),'-o',str(exe)],capture_output=True,text=True)
    assert built.returncode==0,built.stdout+built.stderr
    result=subprocess.run([str(exe)],capture_output=True,text=True)
    assert result.returncode==0,result.stdout+result.stderr
