"""Analytical CPU checks of the production ReSTIR GI DSL math.

The renderer/GPU is never built or launched. The real helper definitions are
compiled with scalar float/vector shims, then checked against transport, ABI,
quantization and reconnection properties rather than reimplemented algorithms.
"""
from functools import lru_cache
from pathlib import Path
import shutil
import subprocess
import tempfile
from unittest import SkipTest
from _restir_cpu import body

ROOT = next(p for p in Path(__file__).resolve().parents if (p / 'src/vision').is_dir())
HEADER = ROOT / 'src/vision/render_core/integrator/restir/gi/restir_gi.h'
SOURCE = HEADER.with_suffix('.cpp')
TEMP = ROOT / '.workspace/tmp/optics-tests/restir-gi-native-math'


def _struct(source, name):
    start = source.index('struct ' + name + ' {')
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + ';'


SHIM = r'''
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
using uint=std::uint32_t;using Uint=uint;using Int=int;using Float=float;using Bool=bool;
#define $if if
struct Float3 {float x{},y{},z{};};
Float3 make_float3(float x,float y,float z){return{x,y,z};}
Float3 make_float3(float x){return{x,x,x};}
Float3 operator+(Float3 a,Float3 b){return{a.x+b.x,a.y+b.y,a.z+b.z};}
Float3 operator-(Float3 a,Float3 b){return{a.x-b.x,a.y-b.y,a.z-b.z};}
Float3 operator-(Float3 a){return{-a.x,-a.y,-a.z};}
Float3 operator*(Float3 a,float b){return{a.x*b,a.y*b,a.z*b};}
Float3 operator*(float b,Float3 a){return a*b;}
Float3 operator/(Float3 a,float b){return{a.x/b,a.y/b,a.z/b};}
Float3 operator/(Float3 a,Float3 b){return{a.x/b.x,a.y/b.y,a.z/b.z};}
float dot(Float3 a,Float3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
float length(Float3 a){return std::sqrt(dot(a,a));}
Float3 normalize(Float3 a){return a/length(a);}
float luminance(Float3 a){return dot(a,{.2126f,.7152f,.0722f});}
Float3 max(Float3 a,float b){return{std::max(a.x,b),std::max(a.y,b),std::max(a.z,b)};}
Float3 max(Float3 a,Float3 b){return{std::max(a.x,b.x),std::max(a.y,b.y),std::max(a.z,b.z)};}
Float3 clamp(Float3 a,float lo,float hi){return{std::clamp(a.x,lo,hi),std::clamp(a.y,lo,hi),std::clamp(a.z,lo,hi)};}
using std::min;using std::max;using std::clamp;using std::abs;using std::round;using std::log2;using std::exp2;
float saturate(float a){return std::clamp(a,0.f,1.f);}
template<class A,class B> A select(bool p,A a,B b){return p?a:A(b);}
template<class T,class V>T cast(V v){return static_cast<T>(v);}
float zero_if_nan_inf(float v){return std::isfinite(v)?v:0.f;}
namespace ocarina {
using std::isinf;using std::isnan;
using ::make_float3;using ::dot;using ::length;using ::normalize;using ::luminance;
using ::min;using ::max;using ::clamp;using ::abs;using ::round;using ::log2;using ::exp2;
using ::saturate;using ::select;using ::cast;using ::zero_if_nan_inf;
template<class T,class V>T as(V v){return std::bit_cast<T>(v);}
}
namespace vision {
template<class T,std::size_t N>using array=std::array<T,N>;
struct Values3 {
    array<float,3> values{};
    float&operator[](uint i){return values.at(i);}const float&operator[](uint i)const{return values.at(i);}
    Float3 as_vec3()const{return{values[0],values[1],values[2]};}
    void set(Float3 v){values={v.x,v.y,v.z};}
};
struct SurfacePoint {
    Values3 pos,ng;
    SurfacePoint*operator->(){return this;}const SurfacePoint*operator->()const{return this;}
    Float3 position()const{return pos.as_vec3();}
    Float3 normal()const{return ng.as_vec3();}void set_normal(Float3 n){ng.set(n);}
    bool valid()const{return dot(normal(),normal())!=0;}void set_position(Float3 p){pos.set(p);}
};
struct GISample {SurfacePoint sp;Values3 Lo;float age{};};
__STORAGE__
__RESERVOIR__
using ReSTIRGIStorageVar=ReSTIRGIStorage;using ReSTIRGIReservoirVar=ReSTIRGIReservoir;
}
__PRODUCTION_HELPERS__
using namespace vision;using namespace vision::restir_gi;
void require(bool value,const char*message){if(!value)throw std::runtime_error(message);}
void near(float actual,double expected,double absolute,const char*message){
    if(!std::isfinite(actual)||std::abs(double(actual)-expected)>absolute){
        std::cerr<<message<<": actual="<<actual<<" expected="<<expected<<'\n';
        throw std::runtime_error(message);
    }
}
uint bits(float v){return std::bit_cast<uint>(v);}
ReSTIRGIReservoir source(float lo=1,float pdf=1,uint mass=1){
    ReSTIRGIReservoir r;r.M=mass;r.weight=1;r.sample.Lo.set(make_float3(lo/pdf));
    r.sample.sp.pos.set({0,0,2});r.sample.sp.ng.set({0,0,-1});return r;
}
void codec_test(){
    static_assert(sizeof(ReSTIRGIStorage)==32,"native reservoir bandwidth ABI");
    require(encode_radiance(make_float3(0))==0,"black must pack exactly zero");
    require(encode_radiance(make_float3(1e-8f))==0,"below native HDR range must pack black");
    auto black=decode_radiance(0);require(black.x==0&&black.y==0&&black.z==0,"black must decode exactly zero");
    // Log-luminance uses midpoint reconstruction with a 1/409.6 octave step.
    const double luminance_bound=std::exp2(.5/409.6)-1+8e-6;
    for(float scale:{1e-5f,.0001f,.1f,1.f,100.f,10000.f,100000.f}){
        for(Float3 chroma:{make_float3(1),make_float3(.2f,.6f,1.f),make_float3(1.f,.4f,.3f)}){
            auto rgb=chroma*scale;auto decoded=decode_radiance(encode_radiance(rgb));
            require(decoded.x>=0&&decoded.y>=0&&decoded.z>=0,"HDR roundtrip produced negative radiance");
            const double relative=std::abs(double(luminance(decoded))/luminance(rgb)-1);
            require(relative<=luminance_bound,"LogLuv luma error exceeded its quantization bound");
        }
    }
    auto r=source(10,.2f,1000);r.age=900;r.weight=std::bit_cast<float>(0x7fc12345u);
    r.sample.sp.pos[0]=std::bit_cast<float>(0x80000000u);
    r.sample.sp.pos[1]=std::bit_cast<float>(0x00800001u);
    r.sample.sp.pos[2]=std::bit_cast<float>(0x7f7fffffu);
    r.sample.sp.ng.set({1,0,0});auto packed=pack(r);auto v=unpack(packed);
    require(packed.words[3]==0xffffu&&v.M==255&&v.age==255,"M/age must saturate independently to uint8");
    require(packed.words[7]==0,"native unused word must remain zero");
    require(bits(v.weight)==bits(r.weight),"reservoir weight must preserve raw float bits");
    for(uint i=0;i<3;++i)require(bits(v.sample.sp.pos[i])==bits(r.sample.sp.pos[i]),"secondary position must preserve raw float bits");
    ReSTIRGIReservoir empty;auto e=unpack(pack(empty));
    require(e.M==0&&e.weight==0,"invalidity is M0, not the decoded normal sentinel");
    require(encode_normal({0,0,1})==0,"native +Z oct normal must encode zero");
    auto z=decode_normal(0);near(z.z,1,1e-7,"native zero encoded normal means +Z");
    float max_error=0;uint random=0x20261108u;
    for(uint i=0;i<10006;++i){
        auto next=[&](){random=random*1664525u+1013904223u;return float(int(random>>8)-8388608)/8388608.f;};
        Float3 n=make_float3(next(),next(),next());
        if(i<6){n=make_float3(0);(&n.x)[i/2]=(i&1)?-1.f:1.f;}
        n=normalize(n);auto d=decode_normal(encode_normal(n));max_error=std::max(max_error,length(n-d));
        require(length(n-d)<.00008f,"oct-snorm16 normal angular precision");
    }
    std::cout<<"PASS codec: native32 ABI, black/HDR, bit fields and 10006 normals; max normal error="<<max_error<<'\n';
}
void jacobian_test(){
    const Float3 y{0,0,0},n{0,0,1},near_receiver{0,0,1},far_receiver{0,0,2};
    near(jacobian(near_receiver,far_receiver,y,n),4,1e-6,"planar solid-angle gain must scale as inverse distance squared");
    near(jacobian(far_receiver,near_receiver,y,n),.25,1e-7,"reverse planar Jacobian");
    const Float3 a{1,0,2},b{0,0,2};const float j=jacobian(a,b,y,n);
    near(j,8/(5*std::sqrt(5.)),2e-7,"off-axis solid-angle Jacobian includes emission cosine");
    near(j*jacobian(b,a,y,n),1,3e-7,"unclamped reconnect Jacobians must be reciprocal");
    near(jacobian(a*13,b*13,y,n),j,3e-7,"solid-angle Jacobian must be scale invariant");
    near(jacobian({0,0,-1},b,y,n),0,0,"back-facing receiver has zero target solid angle");
    near(jacobian(a,{0,0,-1},y,n),0,0,"zero source cosine must not produce infinity");
    near(jacobian(y,b,y,n),0,0,"zero-length connection must not produce NaN");
    for(auto fixture:std::array<std::array<float,3>,8>{{{.0999f,0.f,1.f/3},{.1f,1.f,1.f/3},{.2f,1.f,1.f/3},{1.f,1.f,1.f},{4.f,1.f,3.f},{10.f,1.f,3.f},{10.001f,0.f,3.f},{0.f,0.f,1.f/3}}}){
        Float value=fixture[0];bool accepted=validate_jacobian(value);
        require(accepted==bool(fixture[1]),"native Jacobian acceptance interval must be inclusive [0.1,10]");
        if(accepted)near(value,fixture[2],1e-7,"accepted Jacobian must clamp to [1/3,3]");
    }
    std::cout<<"PASS jacobian: planar/off-axis geometry, reciprocity, scale, degeneracy and acceptance\n";
}
namespace proposal_test {
struct Float4 {Float3 wi;float w;Float3 xyz()const{return wi;}};
Float4 make_float4(float x,float y,float z,float w){return{{x,y,z},w};}
Float4 make_float4(Float3 xyz,float w){return{xyz,w};}
using GISampleVar=GISample;
__CANDIDATE_STORAGE__
struct ReSTIRGICandidateVar {Values3 ng,Lo;};
static_assert(sizeof(ReSTIRGICandidate)+sizeof(Float4)==40,"fresh candidate + proposal ABI");
__CANDIDATE_RESULT__
template<class T>struct Buffer {T value;int reads{};T read(uint){++reads;return value;}};
void check(){
    CandidateTraceResult empty;
    Buffer<Float4> restir_gi_proposals_{empty.proposal};
    Buffer<ReSTIRGICandidateVar> samples_{empty.sample};
    struct {Float3 pos;} receiver{{1,2,3}};
    auto candidate=[&](uint index) __CANDIDATE_LOAD__;
    require(candidate(0).M==1 && !samples_.reads,"a rejected draw still counts");
    restir_gi_proposals_.value.w=0;
    require(candidate(0).M==0 && !samples_.reads,"a skipped pixel must not read stale samples");
    GISample raw;
    raw.Lo.set({.1234567f,123456.75f,1.e-8f});
    auto publish=[&](){
        CandidateTraceResult output;
        output.set(raw,make_float4(0,1,0,.25f));
        restir_gi_proposals_.value=output.proposal;
        samples_.value=output.sample;
    };
    publish();
    auto miss=candidate(0);
    require(miss.weight==4 && miss.sample.sp.pos[1]==50002 && miss.sample.sp.normal().y==-1,
            "a miss must reconstruct the endpoint from direction and retain inverse PDF");
    require(miss.sample.Lo.values==raw.Lo.values,"miss radiance must retain full precision before reuse");
    raw.sp.set_normal({.1234567f,-.9876543f,.1f});
    raw.sp.set_position({-0.f,5.000001f,600000.25f});
    publish();
    auto hit=candidate(0);
    require(hit.weight==4 && hit.M==1 && hit.age==0 && hit.sample.age==0,"fresh hit mass, PDF and age");
    for(uint i=0;i<3;++i){
        require(bits(hit.sample.sp.pos[i])==bits(raw.sp.pos[i]),"keep the exact endpoint, not the direction");
        require(bits(hit.sample.sp.ng[i])==bits(raw.sp.ng[i]),"preserve normal before reuse quantization");
        require(bits(hit.sample.Lo[i])==bits(raw.Lo[i]),"preserve incident radiance before reuse quantization");
    }
    std::cout<<"PASS ReSTIR GI proposal mass, inverse PDF and endpoint selection\n";
}
}
void gain_test(){
    // For cosine proposals, F=rho*p. ReSTIR GI embeds 1/p only in Lbar;
    // the physical contribution rho*Lo must not depend on proposal density.
    ReSTIRGIReservoir combined;float target=0;uint total=0;constexpr float rho=.7f,Lo=2.f;
    for(uint i=0;i<16;++i){
        const float pdf=.002f+.019f*float(i);auto v=source(Lo,pdf,1u+i%3);
        v.sample.sp.pos[0]=float(i);v.age=i;const float F=rho*pdf;
        target=F*v.sample.Lo.as_vec3().x;
        combine(combined,v,.371f,target);total+=v.M;
    }
    require(combined.M==total,"effective confidence must sum all source masses");
    finalize(combined,1.f,target*float(combined.M));
    near(combined.weight*target,rho*Lo,5e-7,"constant transport gain depends on candidate PDF or stream count");
    // A black realization still consumes one sample in the Monte Carlo average.
    ReSTIRGIReservoir masked;auto bright=source(Lo,.2f);float bright_target=rho*.2f*bright.sample.Lo.as_vec3().x;
    combine(masked,bright,.5f,bright_target);
    auto black=source(0,.2f);for(uint i=0;i<3;++i)combine(masked,black,.5f,0.f);
    require(masked.M==4,"black M1 candidates must not be dropped");
    finalize(masked,1.f,bright_target*float(masked.M));
    near(masked.weight*bright_target,rho*Lo/4,2e-7,"black stream mass was lost from normalization");
    // Native basic correction depends on the selected source's target, not
    // automatically on the center receiver target (a common erroneous gain).
    ReSTIRGIReservoir a=source(),b=source();a.sample.sp.pos[0]=1;b.sample.sp.pos[0]=2;b.M=2;b.weight=4;
    for(bool choose_b:{false,true}){
        ReSTIRGIReservoir r;combine(r,a,.5f,2.f);combine(r,b,choose_b?0.f:.9999f,3.f);
        const float selected_target=choose_b?3.f:2.f;
        const float source_target=choose_b?5.f:2.f;
        const float pi_sum=choose_b?13.f:16.f;
        finalize(r,source_target,selected_target*pi_sum);
        near(r.weight*selected_target,choose_b?10.:3.25,2e-6,"basic correction selected-source gain");
    }
    ReSTIRGIReservoir pooled=source();pooled.weight=1;
    auto donor=source();donor.weight=4;donor.M=2;donor.age=7;donor.sample.sp.pos[0]=99;
    require(combine(pooled,donor,.5f,.125f),"RIS equality boundary must select the incoming sample");
    require(pooled.M==3&&pooled.weight==2&&pooled.age==7&&pooled.sample.sp.pos[0]==99,"RIS must copy selected payload/age while retaining pooled mass/weight");
    ReSTIRGIReservoir invalid;invalid.weight=9;finalize(invalid,1,0);near(invalid.weight,0,0,"zero normalization must yield zero weight");
    std::cout<<"PASS gain: cosine/pdf cancellation, confidence mass, black candidates, selected-source basic correction\n";
}
void mis_test(){
    for(float response:{.001f,.1f,1.f,10000.f}){
        const float k=mis_initial_weight(make_float3(response),make_float3(response));
        near(k,.125,1e-7,"equal true/rough Lambert response must give native fresh weight1/8");
        near(1-k,.875,1e-7,"native reused Lambert weight must be7/8");
        near((1-k)*3.f+k*3.f,3,1e-6,"equal fresh/reused estimators must conserve transport gain");
    }
    near(mis_initial_weight(make_float3(0),make_float3(0)),0,0,"black true BSDF has zero initial MIS weight");
    near(mis_initial_weight(make_float3(-1),make_float3(-1)),0,0,"negative true BSDF must clamp to black");
    near(mis_initial_weight(make_float3(1e8f),make_float3(1e8f)),.125,1e-7,"native BRDF upper clamp is applied before ratio");
    near(mis_initial_weight(make_float3(1e-5f),make_float3(0)),1./1331,2e-9,"rough BRDF floor protects the native cubic MIS ratio");
    // Native GI target/boiling use Rec.709, while final MIS/material similarity
    // use the historical projection. Gray tests cannot distinguish the two.
    for(auto c:std::array<std::array<double,5>,3>{{
        {1,0,0,.2126,.299},{0,1,0,.7152,.587},{0,0,1,.0722,.114}}}){
        Float3 rgb{float(c[0]),float(c[1]),float(c[2])};
        near(luminance_709(rgb),c[3],3e-8,"target/boiling must retain exact native Rec.709 coefficients");
        near(luminance_legacy(rgb),c[4],3e-8,"final MIS/similarity must retain native historical coefficients");
    }
    require(luminance_legacy({1,0,0})>.25f&&luminance_709({1,0,0})<.25f,
            "red-versus-black similarity fixture must distinguish the native 0.25 threshold");
    const std::array<std::array<Float3,2>,4> colored{
        std::array<Float3,2>{Float3{1,0,0},Float3{0,1,0}},
        std::array<Float3,2>{Float3{0,0,1},Float3{1,0,0}},
        std::array<Float3,2>{Float3{4,.05f,.05f},Float3{.05f,4,.05f}},
        std::array<Float3,2>{Float3{.6f,.4f,.2f},Float3{.15f,.25f,.8f}}};
    const std::array<double,4> expected{
        std::pow(.299/(.299+.587+.0001*(.299+.114)),3),
        std::pow(.114/(.114+.299+.0001*(.587+.114)),3),
        std::pow(1.23105/3.5997,3),std::pow(.437/.7198,3)};
    for(size_t i=0;i<colored.size();++i){
        const auto exact=clamp(colored[i][0],0.f,1e4f),rough=clamp(colored[i][1],1e-4f,1e4f);
        const float actual=mis_initial_weight(colored[i][0],colored[i][1]);
        near(actual,expected[i],8e-8,"colored final MIS must match historical native luminance");
        const double rec709_weight=std::pow(double(luminance_709(exact))/luminance_709(exact+rough),3);
        require(std::abs(actual-rec709_weight)>1e-3,"colored fixture must detect accidental Rec.709 final MIS");
    }
    std::cout<<"PASS mis: Lambert partition, gain, black/clamps, distinct target/legacy luminance and four colored native MIS fixtures\n";
}
struct Receiver {
    struct {
        Float3 ng{0,0,1},wo{0,0,1};
        uint id{};
        uint material_id()const{return id;}
    } it;
    bool glass{};
    bool transmission_receiver()const{return glass;}
    bool transmission_path()const{return glass;}
    Float3 normal{0,0,1}, diffuse_guide{.2f,.2f,.2f}, specular_guide{};
    struct { float x{}, y{.4f}; } roughness;
    float depth{8.f};
    uint plane_hash{27};
    bool valid{true};
};
bool similar(const Receiver &a,const Receiver &b,Float normal_threshold,Float depth_threshold,
             Float expected_depth) __SIMILAR__
void transmission_test(){
    Receiver a,b;
    auto accepts=[&](){return similar(a,b,.8f,.1f,8.f);};
    a.glass=b.glass=true;
    require(accepts(),"matching glass receivers must reuse");
    b.it.id++;
    require(!accepts(),"different glass materials must not share a sample");
    b.it.id=a.it.id;
    b.it.wo.z=-1.f;
    require(!accepts(),"opposite sides of glass must reject reuse");
    a.it.wo.z=-1.f;
    require(accepts(),"matching interior glass receivers must reuse");
    a.glass=b.glass=false;
    b.it.id++;
    require(accepts(),"regular materials still match by guides");
    std::cout<<"PASS transmission reuse gates\n";
}
namespace prefix_test {
using Float4x4=std::array<proposal_test::Float4,3>;
__TRANSFORM_VECTOR__
void check(){
    // Two parallel interfaces. The two refractions cancel in direction,
    // but leave a lateral offset in the physical endpoint.
    struct Camera {
        Float3 origin()const{return{3,0,1};}
        Float3 direction()const{return{.6f,0,.8f};}
    } ray;
    auto camera=&ray;
    Float3 d=ray.direction(), inside={.4f,0,std::sqrt(.84f)};
    Float3 point=ray.origin()+d*2.f+inside+d*3.f;
    Float travelled=6.f;
    Float4x4 matrix={{{{1,0,0},0},{{0,1,0},0},{{0,0,1},0}}};
    __VIRTUAL_POINT__
    require(length(virtual_point-point)>.2f,"test must distinguish the offset exit");
    near(length(virtual_point-ray.origin()-d*6.f),0.f,1.e-6f,"unfolded hit must project back to the camera ray");
    matrix[0].wi={0,0,-1};matrix[2].wi={1,0,0};
    Float3 delta={1,2,3},previous_virtual_point;
    __PREVIOUS_POINT__
    near(length(previous_virtual_point-virtual_point-Float3{-3,2,1}),0.f,1.e-6f,"rotate only receiver motion");
}
}
void depth_guide_test(){
    prefix_test::check();
    Receiver a,b;
    auto accepts=[&](float projected_depth=8.f){
        return similar(a,b,.8f,.1f,projected_depth);
    };
    require(accepts(),"identical receivers must reuse");
    a.depth=2.f;
    require(accepts(8.f)&&!accepts(2.f),"the previous-camera predicted depth must control reprojection");
    b.normal={0,0,-1};
    require(!accepts(),"reprojection must reject an opposite-facing surface");
    b.normal=a.normal;
    require(!accepts(12.f),"an exposed background must reject the previous occluder even on the last attempt");
    b.plane_hash++;
    require(!accepts(),"reprojection cannot cross a private plane branch");
    b=a;b.roughness.y=.99f;
    require(!accepts(2.f),"roughness boundary must reject reuse");
    b=a;b.diffuse_guide=make_float3(.8f);
    require(!accepts(2.f),"diffuse guide boundary must reject reuse");
    b=a;b.specular_guide=make_float3(.8f);
    require(!accepts(2.f),"specular guide boundary must reject reuse");
    b=a;b.valid=false;
    require(!accepts(2.f),"invalid history cannot supply a temporal sample");
    std::cout<<"PASS ReSTIR GI projected depth, receiver normals, materials and private branch gates\n";
}
namespace reuse_pixel_test {
struct Uint2 {
    uint x,y;
    Uint2 xy()const{return *this;}
    bool operator==(const Uint2&)const=default;
};
Uint2 make_uint2(uint x,uint y){return{x,y};}
Uint2 make_uint2(uint v){return{v,v};}
Uint2 operator+(Uint2 a,Uint2 b){return{a.x+b.x,a.y+b.y};}
Uint2 operator&(Uint2 a,Uint2 b){return{a.x&b.x,a.y&b.y};}
Uint2 operator*(Uint2 a,uint b){return{a.x*b,a.y*b};}
Uint2 lane;
Uint2 dispatch_idx(){return lane;}
__REUSE_PIXEL__
__GI_PHASE__
__REUSE_SAMPLER__
void check_streams(){
    const Uint2 phases[]={{0,0},{1,1},{1,0},{0,1}};
    for(uint frame=0;frame<8;++frame)
        require(gi_phase(frame)==phases[frame%4],"GI sampling must cover all four subpixels");
    // Original native GI resampling sequence, before the sampler consolidation.
    // Interleave the draws to catch accidental sharing of mutable state.
    using Pass=ReuseSampler::Pass;
    auto verify=[](Uint2 pixel,uint frame,std::array<uint,3> t,std::array<uint,3> s){
        ReuseSampler temporal(pixel,frame,Pass::Temporal),spatial(pixel,frame,Pass::Spatial);
        for(unsigned i=0;i<t.size();++i){
            require(temporal.next_1d()*16777216.f==t[i],"temporal reservoir stream changed");
            require(spatial.next_1d()*16777216.f==s[i],"spatial reservoir stream changed");
        }
    };
    verify({0,0},0,{5450062,5364703,9245217},{10802076,1422487,251895});
    verify({631,257},28,{10056759,8832736,3785888},{12454431,1136085,7545461});
    std::cout<<"PASS ReSTIR GI deterministic temporal and spatial reservoir draws\n";
}
void check(){
    // Exercise both sides of the 8-pixel workgroup and 64/128-row stripe boundaries.
    for(Uint2 size: {Uint2{1,1},{7,129},{8,8},{9,63},{16,64},{19,65},{31,127},
                     {24,128},{9,129},{25,129},{137,257},{1536,825},{1919,1079},{1920,1080}}){
        std::vector<unsigned char> visits(size.x*size.y);
        for(uint y=0;y<size.y;y+=8)for(uint x=0;x<size.x;x+=8){
            lane={x,y};
            const auto base=reuse_pixel(size);
            require((base.x%8==0 && base.y%8==0),"reuse must keep workgroups aligned");
            if(x+8>size.x || y+8>size.y)
                require(base==lane,"partial workgroups must stay at their original edges");
            if(x==8 && y==0 && size.x>=16 && size.y>=128)
                require(base==Uint2{0,8},"complete stripes must traverse neighboring groups vertically");
            for(uint dy=0;dy<8;dy++)for(uint dx=0;dx<8;dx++){
                lane={x+dx,y+dy};
                const auto pixel=reuse_pixel(size);
                require(pixel==base+Uint2{dx,dy},"all 64 lanes must stay together in local order");
                const bool inside=lane.x<size.x && lane.y<size.y;
                require(inside==(pixel.x<size.x && pixel.y<size.y),"padding must never exchange with valid pixels");
                if(inside)require(++visits[pixel.y*size.x+pixel.x]==1,"duplicate reuse pixel");
            }
        }
        require(std::all_of(visits.begin(),visits.end(),[](auto n){return n==1;}),"missing reuse pixel");
    }
    std::cout<<"PASS ReSTIR GI spatial pixel permutation, padded edges and 8x8 lane order\n";
}
}
struct History {
    static constexpr uint InvalidUI32 = ~0u;
    class ReservoirHistory __RESERVOIR_HISTORY__;
    ReservoirHistory history_;
    __GI_PARAM__
    uint previous_frame_ = InvalidUI32, previous_jitter_ = InvalidUI32, stationary_frames_ = 0;
    void reset() __RESET_HISTORY__
    bool update_cone(bool stationary, uint max_age_, bool relax=true) {
        auto uses_relax=[&]{return relax;};
        __STATIONARY_COUNT__
        __SETTLED__
        return settled!=0;
    }
    bool dispatch(uint frame_index, bool reuse, uint jitter) {
        GIParam param;
        param.temporal=reuse; param.camera_jitter=jitter;
        __DISPATCH_HISTORY__
        return param.temporal;
    }
};
using GIParam=History::GIParam;
uint search_budget(uint requested, bool spatial=true) {
    GIParam param;
    param.N=requested; param.spatial=spatial;
    __SPATIAL_BUDGET__
    return count;
}
namespace neighbor_test {
struct Float2 {float x,y;};
struct Int2 {int x,y;bool operator==(const Int2&)const=default;};
Float2 operator*(Float2 a,float scale){return {a.x*scale,a.y*scale};}
Int2 operator+(Int2 a,Int2 b){return {a.x+b.x,a.y+b.y};}
Int2& operator+=(Int2& a,Int2 b){return a=a+b;}
Int2 operator-(Int2 a,Int2 b){return {a.x-b.x,a.y-b.y};}
float dot(Float2 a,Float2 b){return a.x*b.x+a.y*b.y;}
Int2 operator-(Int2 a,int b){return {a.x-b,a.y-b};}
Int2 make_int2(int v){return {v,v};}
Int2 make_int2(int x,int y){return {x,y};}
Int2 make_int2(Int2 v){return v;}
Int2 min(Int2 a,Int2 b){return {std::min(a.x,b.x),std::min(a.y,b.y)};}
using std::min;
Int2 make_int2(Float2 v){return {int(v.x),int(v.y)};}
Float2 round(Float2 v){return {std::round(v.x),std::round(v.y)};}
Float2 operator+(Float2 a,Float2 b){return {a.x+b.x,a.y+b.y};}
Float2 operator+(Float2 a,float b){return {a.x+b,a.y+b};}
Float2 operator-(Float2 a,Float2 b){return {a.x-b.x,a.y-b.y};}
Float2 operator-(Float2 a,float b){return {a.x-b,a.y-b};}
Float2 floor(Float2 a){return {std::floor(a.x),std::floor(a.y)};}
Float2 make_float2(reuse_pixel_test::Uint2 a){return {float(a.x),float(a.y)};}
using reuse_pixel_test::gi_phase;
__PREVIOUS_COORD__
__HALF_RATE_HISTORY__
__GI_PERMUTE__
uint history_mass(uint limit, uint mass, bool half=false, bool bright=false) {
    GIParam param;
    struct {uint limit;} temporal_{limit};
    __HISTORY_LIMIT__
    Uint history_limit=param.history_limit;
    Int mask=3;
    if(half) half_rate_history({},1.f,make_float3(bright?1.f:.4f),true,0u,mask,history_limit);
    struct {uint M;} history{mass};
    __HISTORY_CLAMP__
    return history.M;
}
void check_projection(){
    auto policy=[](Float2 motion,float roughness,float albedo,bool relax=true,uint random=0u){
        Int mask=3;
        Uint limit=10;
        half_rate_history(motion,roughness,make_float3(albedo),relax,random,mask,limit);
        return Int2{mask,int(limit)};
    };
    require(policy({},1,1)==Int2{3,8},"decorrelate bright matte receivers");
    require(policy({},1,1,true,16u)==Int2{1,8},"also keep nearby matte history");
    require(policy({0,.5f},1,1,true,16u)==Int2{3,5},"ignore permutation bit during motion");
    require(policy({0,.5f},1,1)==Int2{3,5},"motion must retire history quickly");
    require(policy({},.3f,1)==Int2{1,5}&&policy({},1,.5f)==Int2{1,5},"protect glossy and darker receivers");
    require(policy({},1,1,false)==Int2{1,5},"preserve non-RELAX reuse");
    for(uint seed=0;seed<16;++seed){
        for(int i=0;i<4;++i){
            Int2 p{16+i,24+i};
            int mask=policy({.25f,0.f},.3f,1.f).x;
            Int2 q=permute(p,seed,mask);
            require(std::abs(p.x-q.x)==1 && std::abs(p.y-q.y)==1,"half-rate subpixel motion must swap adjacent cells");
            require(permute(q,seed,mask)==p,"permutation must not collapse neighbors");
            int dx=seed&3,dy=(seed>>2)&3;
            Int2 expected{((p.x+dx)^3)-dx,((p.y+dy)^3)-dy};
            require(permute(p,seed,3)==expected,"full-rate permutation changed");
        }
    }
    auto half_resolution=[](){return true;};
    for(uint frame=1;frame<=4;++frame){
        Int2 projected;
        Float2 motion{};
        __PROJECT__;
        auto phase=make_float2(gi_phase(frame));
        Float2 film=Float2{800.5f,600.5f}+phase;
        project(film,true);
        require(projected==Int2{400,300},"changing subpixel phase moved a static reservoir");
        motion={2.f,-4.f};
        project(film,true);
        require(projected==Int2{399,302},"motion must stay in full-resolution units");
        auto prev=make_float2(gi_phase(frame-1));
        motion=phase-prev+Float2{1.25f,-1.25f};
        project(film,false);
        require(projected==Int2{399,301},"projection ignored previous subpixel phase");
    }
    std::cout<<"PASS half-rate GI projection and subpixel ties\n";
}
Int2 clamp(Int2 v,Int2 lo,Int2 hi){return {std::clamp(v.x,lo.x,hi.x),std::clamp(v.y,lo.y,hi.y)};}
void check(){
    GIParam param;
    param.s_radius=1.f;
    Int2 pixel{400,300},resolution{1920,1080};
    struct Offsets {Float2 read(uint i){return i==0 ? Float2{.85f,-.1f} : Float2{-.85f,.1f};}} neighbors_;
    Uint start=8191u;
    Receiver surface;
    bool half=false;
    auto half_resolution=[&](){return half;};
    __NEIGHBOR_PIXEL__;
    auto accepted=[&](){
        Uint index=pixel.x+pixel.y*resolution.x;
        int neighbors=0;
        for(Uint i=0;i<2;++i){
            __NEIGHBOR_GATE__
            ++neighbors;
        }
        return neighbors;
    };
    require(neighbor_pixel(0)==Int2{399,300} && neighbor_pixel(1)==Int2{401,300},
            "unit-radius disk must reach both adjacent pixels across table wrap");
    require(accepted()==2,"both distinct neighbors should be used");
    pixel.x=0;
    require(accepted()==1,"clamping at the edge must not count the center twice");
    pixel.x=400;
    param.s_radius=30.f;
    require(neighbor_pixel(1).x>410,"opaque surfaces use the configured radius");
    surface.glass=true;
    require(neighbor_pixel(1).x==404,"refraction must draw from a local neighborhood");
    half=true;
    require(neighbor_pixel(1).x==402,"refraction cap must be in full-resolution pixels");
    surface.glass=false;
    require(neighbor_pixel(1).x==413,"half-resolution grid must preserve the screen-space radius");
    param.s_radius=0.f;
    require(accepted()==0,"zero radius must not multiply the center reservoir mass");
    std::cout<<"PASS ReSTIR GI spatial rounding, table wrap and center exclusion\n";
}
}
void check_spatial_history(bool half, bool glass){
    auto half_resolution=[&]{return half;};
    struct {bool glass; bool transmission_path() const{return glass;}} surface{glass};
    struct Target {
        uint writes=0, pixel=0, value=0;
        void write_at(uint i,uint v){++writes;pixel=i;value=v;}
    } history;
    auto field2d_view=[](Target& t)->Target&{return t;};
    const uint index=7, packed_input=11, packed_result=42;
    __SPATIAL_HISTORY__
    require(history.writes==1 && history.pixel==index && history.value==packed_input,
            "spatial winners must not feed the next frame's temporal reservoir");
}
void history_test(){
    for(bool half:{false,true})for(bool glass:{false,true})check_spatial_history(half,glass);
    using neighbor_test::history_mass;
    require(history_mass(10,50)==10,"full-rate GI must retain the configured history limit");
    require(history_mass(9,50,true,true)==7&&history_mass(9,2,true,true)==2,"never manufacture matte history");
    require(history_mass(6,50)==6&&history_mass(18,50)==18,"honor short and long histories");
    require(history_mass(10,1)==1&&history_mass(10,0)==0,"never create missing history");
    require(history_mass(10,50,true)==5 && history_mass(9,50,true)==5,"scale the half-rate reuse budget");
    require(history_mass(1,50,true)==1 && history_mass(0,50,true)==0,"respect small and disabled history limits");
    require(history_mass(10,2,true)==2,"do not reduce the mass of a young reservoir");
    require(search_budget(4)==4&&search_budget(3)==3,"use the complete spatial budget");
    require(search_budget(40)==32,"spatial neighbor mask has 32 bits");
    require(search_budget(4,false)==0,"spatial off must stay off");
    History history;
    require(!history.dispatch(0,true,0),"the first frame must start with cold history");
    require(history.dispatch(1,true,0),"the next frame may reuse a matching lattice");
    require(!history.dispatch(3,true,0),"a frame gap must reject history");
    require(!history.dispatch(4,true,1),"changing primary jitter must reject history");
    require(!history.dispatch(5,false,1),"the temporal reuse switch must be respected");
    require(history.dispatch(6,true,1),"consecutive matching frames must resume temporal reuse");
    require(!history.update_cone(true,2) && !history.update_cone(false,2),"motion must restart settling");
    require(!history.update_cone(true,2) && history.update_cone(true,2),"wait for a full reservoir lifetime");
    require(!history.update_cone(true,2,false),"only RELAX reconstructs missing highlights");
    history.reset();
    require(!history.update_cone(true,2) && !history.update_cone(true,0),"reset or disabled history must keep support");
    require(!history.dispatch(7,true,1),"explicit reset must clear previously accepted history");
    std::cout<<"PASS ReSTIR GI frame continuity, camera sampling lattice, temporal switch and reset\n";
}
__GLOSSY_TOLERANCE__
void half_signal_test(){
    auto repair_stride=[](bool compact,uint half,float roughness,float age,neighbor_test::Int2 pixel={1919,400}){
        using namespace neighbor_test;
        struct {struct {float history_fix_stride;} settings; uint half_resolution_gi; Int2 size;} p{{14.f},half,{1920,1080}};
        struct {struct {float w;} normal_roughness;} center{{roughness}};
        struct {float x;} meta{age};
        using std::floor;
        __REPAIR_STRIDE__
        return stride;
    };
    for(int age=1;age<=4;++age){
        int full=repair_stride(true,0,1.f,age);
        require(repair_stride(true,1,1.f,age)==2*full,"repair matte history in GI cells");
        int reach=4*14;
        require(repair_stride(true,1,1.f,age,{500,reach-1})==2*full,"repair the top border too");
        require(repair_stride(true,1,1.f,age,{reach,500})==full,"preserve interior silhouettes");
        require(repair_stride(true,1,.3f,age)==full,"preserve glossy repair support");
        require(repair_stride(false,1,1.f,age)==full,"non-compact repair must keep the configured stride");
    }
    require(glossy_tolerance(.3f,true)<.005f && glossy_tolerance(.3f,false)>.05f,
            "reject off-axis chrome only with stable history");
    require(glossy_tolerance(1,true)==glossy_tolerance(1,false),"keep rough surfaces unchanged");
    require(glossy_tolerance(0,true)>0.f,"a perfect mirror must accept the aligned tap");
    auto weight=[](float cosine){
        float dr=0.f, glossy=0.f, tolerance=glossy_tolerance(.3f,true);
        __GLOSSY_WEIGHT__
        return glossy;
    };
    require(weight(1)==1 && weight(.99f)==0 && weight(.999f)>weight(.998f),"normal cone weights");
    auto normalize_specular=[](float specular,float ws){
        __SPECULAR_NORMALIZE__
        return specular;
    };
    float ws=weight(1)+weight(.999f);
    require(std::abs(normalize_specular(2*weight(1)+2*weight(.999f),ws)-2)<1e-6f,"preserve constant radiance");
    require(normalize_specular(0,0)==0,"missing support must not produce NaNs");
    struct Guide {Float3 throughput_flags;};
    auto transfer=[](Guide center,Guide neighbor){
        Float3 diffuse_ratio{};
        __DIFFUSE_RATIO__
        return diffuse_ratio;
    };
    auto same=transfer({{.04f,.5f,1.f}},{{.04f,.5f,1.f}});
    require(same.x==1 && same.y==1 && same.z==1,"the sampled texel must keep its radiance");
    auto tint=transfer({{.1f,.25f,1.f}},{{1.f,.5f,0.f}});
    require(tint.x==.25f && tint.y==.5f && tint.z==4.f,"bound albedo transfer per channel");

    constexpr uint SplitResidual=4,TruncatedSuffix=8,Transmission=16;
    auto support=[](float wd,float ws,float distance,float direct_hit){
        struct {float w;} diffuse{distance},d{direct_hit};
        __GI_SUPPORT__
        float support=diffuse.w;
        __GI_MERGE__
        return d.w;
    };
    auto keep=[](bool valid,float tag,uint flags) __GI_HISTORY_WEIGHT__;
    float hole=support(0,0,0,7), glossy=support(1,0,0,7);
    require(hole==-2 && glossy==-1,"DI must preserve missing GI lobes");
    require(support(1,1,2,7)==7,"keep merged hit distance for supported taps");
    require(keep(true,support(1,1,0,0),0)==0,"a valid black sample must update history");
    require(keep(false,hole,0)==0,"never restore invalid history or affect full rate");
    require(keep(true,hole,0)==1 && keep(true,glossy,0)==1,"preserve a missing opaque lobe");
    require(keep(true,hole,Transmission)>0 && keep(true,hole,Transmission)<1,
            "refracted paths need a responsive contribution");
    auto history=[](uint half,uint branch,uint flags,float complete,float cosine,float roughness,float parallax){
        struct {uint half_resolution_gi;} p{half};
        struct {struct {uint z,w;} identity;} g{{branch,flags}};
        struct {float bicubic;Float3 normal_roughness;} surface{complete,{0,0,cosine}};
        Float3 normal{0,0,1};
        Float history_length=32,limit=5,specular_limit=32;
        auto lerp=[](float t,float a,float b){return a+(b-a)*t;};
        __HALF_HISTORY__
        return std::pair{history_length,min(history_length,specular_limit)};
    };
    const std::pair cold{5.f,5.f},warm{32.f,32.f};
    require(history(1,1,0,1,1,.8f,2)==warm,"continuous diffuse receiver lost history");
    require(history(1,1,0,1,1,.1f,2)==std::pair{32.f,5.f},"glossy reflection retained diffuse history");
    require(history(0,1,0,1,1,.8f,2)==cold,"full resolution must retain the original parallax cap");
    require(history(1,1,0,0,1,.8f,2)==cold,"partial footprint extended history");
    require(history(1,1,0,1,.9f,.8f,2)==cold,"surface normal mismatch extended history");
    require(history(1,5,0,1,1,.8f,2)==cold,"secondary path extended history");
    for(auto flag:{SplitResidual,TruncatedSuffix,Transmission})
        require(history(1,1,flag,1,1,.8f,2)==cold,"split or transmitted path extended history");
    require(history(0,1,0,1,1,.1f,0)==warm,"static camera shortened history");
    std::cout<<"PASS half-rate GI albedo transfer and temporal support\n";
}
int main(int argc,char**argv){
    try{
        require(argc==2,"choose analytical fixture");std::string which=argv[1];
        if(which=="proposal")proposal_test::check();
        else if(which=="codec")codec_test();else if(which=="jacobian")jacobian_test();
        else if(which=="transmission")transmission_test();
        else if(which=="gain")gain_test();else if(which=="mis")mis_test();
        else if(which=="depth")depth_guide_test();else if(which=="history")history_test();
        else if(which=="reuse_pixel")reuse_pixel_test::check();
        else if(which=="half_projection")neighbor_test::check_projection();
        else if(which=="neighbors")neighbor_test::check();
        else if(which=="reuse_streams")reuse_pixel_test::check_streams();
        else if(which=="half_signal")half_signal_test();
        else require(false,"unknown fixture");return 0;
    }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}
}
'''


@lru_cache(maxsize=1)
def _binary():
    assert HEADER.exists() and SOURCE.exists(), 'Production ReSTIR GI component is absent'
    source = SOURCE.read_text(encoding='utf-8-sig')
    start = source.index('namespace vision::restir_gi {')
    end_token = '}// namespace vision::restir_gi'
    end = source.index(end_token, start) + len(end_token)
    helpers = source[start:end]
    header = HEADER.read_text(encoding='utf-8-sig')
    program = SHIM.replace('__PRODUCTION_HELPERS__', helpers)
    upsample = body(source, 'void ReSTIRGI::upsample(')[1]
    program = program.replace('__GLOSSY_TOLERANCE__', ''.join(body(source, 'static Float glossy_tolerance(')))
    start = upsample.index('glossy = saturate(')
    program = program.replace('__GLOSSY_WEIGHT__', upsample[start:upsample.index(';', start)+1])
    start = upsample.index('specular /= max(ws')
    program = program.replace('__SPECULAR_NORMALIZE__', upsample[start:upsample.index(';', start)+1])
    start = upsample.index('diffuse_ratio = clamp(')
    program = program.replace('__DIFFUSE_RATIO__', upsample[start:upsample.index(';', start)+1].replace('.xyz()', ''))
    for marker, token in [('__GI_SUPPORT__', 'diffuse.w = select(wd'),
                          ('__GI_MERGE__', 'd.w = select(support')]:
        start = source.index(token)
        program = program.replace(marker, source[start:source.index(';', start)+1])
    relax = (ROOT / 'src/vision/render_core/denoiser/ReLAX/temporal_accumulator.cpp').read_text(encoding='utf-8-sig')
    fix = (ROOT / 'src/vision/render_core/denoiser/ReLAX/history_fix.cpp').read_text(encoding='utf-8-sig')
    start = fix.index('constexpr int radius')
    program = program.replace('__REPAIR_STRIDE__', fix[start:fix.index('$for(Int y', start)])
    program = program.replace('__GI_HISTORY_WEIGHT__', body(relax, 'Float gi_history_weight(')[1])
    start = relax.index('specular_limit = lerp(')
    end = relax.index(';', relax.index('history_length = min(history_length, lerp(', start))
    program = program.replace('__HALF_HISTORY__', relax[start:end+1].replace('.xyz()', ''))
    prefix = SOURCE.with_name('restir_gi_candidate.cpp').read_text(encoding='utf-8-sig')
    program = program.replace('__TRANSFORM_VECTOR__', ''.join(body(prefix, 'Float3 transform_vector(')))
    for marker, start in [('__VIRTUAL_POINT__', 'Float3 virtual_point ='),
                          ('__PREVIOUS_POINT__', 'previous_virtual_point = virtual_point +')]:
        i = prefix.index(start)
        program = program.replace(marker, prefix[i:prefix.index(';', i)+1])
    result = HEADER.with_name('restir_gi_candidate.h').read_text(encoding='utf-8-sig')
    program = program.replace('__CANDIDATE_STORAGE__', _struct(result, 'ReSTIRGICandidate'))
    program = program.replace('__CANDIDATE_RESULT__', _struct(result, 'CandidateTraceResult'))
    candidate = body(source, 'ReSTIRGIReservoirVar ReSTIRGI::candidate(')[1]
    # Exercise the actual proposal and endpoint logic before normal / radiance quantization.
    load = candidate[:candidate.index('Uint2 encoded =')] + candidate[candidate.index('r.weight = 1.f /'):]
    program = program.replace('__CANDIDATE_LOAD__', load)
    program = program.replace('__SIMILAR__', body(source, 'Bool ReSTIRGI::similar(')[1])
    program = program.replace('__REUSE_PIXEL__', ''.join(body(source, 'Uint2 reuse_pixel(')))
    program = program.replace('__GI_PHASE__', ''.join(body(source, 'static Uint2 gi_phase(')))
    program = program.replace('__REUSE_SAMPLER__', _struct(source, 'ReuseSampler'))
    common = (HEADER.parent.parent / 'common.h').read_text(encoding='utf-8-sig')
    program = program.replace('__RESERVOIR_HISTORY__', body(common, 'class ReservoirHistory')[1])
    program = program.replace('__GI_PARAM__', _struct(header, 'GIParam'))
    temporal = body(source, 'void ReSTIRGI::compile_temporal(')[1]
    program = program.replace('__PREVIOUS_COORD__', ''.join(body(common, 'inline Float2 previous_reservoir_coord(')))
    program = program.replace('__GI_PERMUTE__', ''.join(body(source, 'Int2 permute(')))
    program = program.replace('__HALF_RATE_HISTORY__', ''.join(body(source, 'static void half_rate_history(')))
    program = program.replace('__PROJECT__', ''.join(body(temporal, 'auto project =')))
    program = program.replace('__HISTORY_CLAMP__', temporal[temporal.index('history.M = min('):temporal.index('history.age +=')])
    params = body(source, 'GIParam ReSTIRGI::construct_param(')[1]
    program = program.replace('__HISTORY_LIMIT__', params[params.index('param.history_limit ='):params.index('param.t_dot =')])
    spatial = body(source, 'void ReSTIRGI::compile_spatial(')[1]
    start = spatial.index(';', spatial.index('auto history =')) + 1
    end = spatial.index('Float3 radiance =', start)
    program = program.replace('__SPATIAL_HISTORY__', spatial[start:end].replace('$else', 'else'))
    program = program.replace('__NEIGHBOR_PIXEL__', ''.join(body(spatial, 'auto neighbor_pixel =')).replace('Float2 offset =', spatial[spatial.index('Float radius ='):spatial.index('auto neighbor_pixel')] + 'Float2 offset ='))
    gate = spatial[spatial.index('Int2 p = neighbor_pixel(i);'):spatial.index('auto neighbor_surface =')]
    program = program.replace('__NEIGHBOR_GATE__', gate.replace('$if', 'if').replace('$continue', 'continue'))
    program = program.replace('__SPATIAL_BUDGET__', spatial[spatial.index('Uint count ='):spatial.index('Float radius =')].replace('$if', 'if'))
    dispatch = body(source, 'CommandBatch ReSTIRGI::dispatch_final(')[1]
    end = dispatch.index(';', dispatch.index('previous_jitter_ = param.camera_jitter')) + 1
    program = program.replace('__DISPATCH_HISTORY__', dispatch[dispatch.index('bool history_valid'):end])
    program = program.replace('__RESET_HISTORY__', body(source, 'void ReSTIRGI::reset_history(')[1])
    for marker, token in [('__STATIONARY_COUNT__', 'stationary_frames_ = stationary ?'),
                          ('__SETTLED__', 'const uint settled = uses_relax()')]:
        start = source.index(token)
        program = program.replace(marker, source[start:source.index(';', start)+1])
    program = program.replace('__STORAGE__', _struct(header, 'ReSTIRGIStorage'))
    program = program.replace('__RESERVOIR__', _struct(header, 'ReSTIRGIReservoir'))
    compiler = shutil.which('g++') or shutil.which('clang++') or shutil.which('cl')
    if not compiler:
        raise SkipTest('ReSTIR GI analytical CPU tests require a C++20 compiler')
    TEMP.mkdir(parents=True, exist_ok=True)
    directory = tempfile.TemporaryDirectory(prefix='production-', dir=TEMP)
    path = Path(directory.name)
    cpp, binary = path / 'native_math.cpp', path / 'native_math.exe'
    cpp.write_text(program, encoding='utf-8')
    if Path(compiler).stem.lower() == 'cl':
        args = ['/nologo', '/std:c++20', '/utf-8', '/EHsc', str(cpp), '/Fe:' + str(binary)]
    else:
        args = ['-std=c++20', '-O0', str(cpp), '-o', str(binary)]
    result = subprocess.run([compiler, *args], cwd=path, capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
    return directory, binary


def _run(fixture):
    _, binary = _binary()
    result = subprocess.run([str(binary), fixture], capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout.startswith('PASS '), result.stdout
    print(result.stdout.strip())


def test_restir_gi_native32_storage_and_hdr_quantization():
    _run('codec')


def test_restir_gi_solid_angle_reconnection_geometry():
    _run('jacobian')


def test_restir_gi_transport_gain_and_black_stream_mass():
    _run('gain')


def test_restir_gi_proposal_mass_pdf_and_endpoint():
    _run('proposal')


def test_glass_reuse_checks_interface_side_and_material():
    _run('transmission')


def test_restir_gi_final_mis_partition_and_clamp_boundaries():
    _run('mis')


def test_restir_gi_temporal_depth_guide_uses_the_receiver_guide_domain():
    _run('depth')

def test_half_rate_gi_projection_tracks_the_previous_sampling_phase():
    _run('half_projection')


def test_half_rate_gi_material_transfer_and_reprojection_support():
    _run('half_signal')


def test_restir_gi_temporal_lattice_and_reset():
    _run('history')


def test_restir_gi_spatial_pixel_permutation_and_padded_workgroups():
    _run('reuse_pixel')


def test_restir_gi_spatial_neighbors_exclude_center():
    _run('neighbors')


def test_restir_gi_native_temporal_and_spatial_streams():
    _run('reuse_streams')


if __name__ == '__main__':
    try:
        for fixture in ('codec', 'jacobian', 'proposal', 'gain', 'transmission', 'mis', 'depth', 'history', 'neighbors', 'reuse_pixel', 'reuse_streams'):
            _run(fixture)
    except SkipTest as reason:
        print(reason)
        raise SystemExit(77)
