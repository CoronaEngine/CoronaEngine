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
using GISampleVar=GISample;
__CANDIDATE_RESULT__
template<class T>struct Buffer {T value;int reads{};T read(uint){++reads;return value;}};
void check(){
    CandidateTraceResult empty;
    Buffer<Float4> restir_gi_proposals_{empty.proposal};
    Buffer<GISample> samples_{empty.sample};
    struct {Float3 pos;} receiver{{1,2,3}};
    auto candidate=[&](uint index) __CANDIDATE_LOAD__;
    require(candidate(0).M==1 && !samples_.reads,"a rejected draw still counts");
    restir_gi_proposals_.value.w=0;
    require(candidate(0).M==0 && !samples_.reads,"a skipped pixel must not read stale samples");
    restir_gi_proposals_.value={{0,1,0},.25f};
    auto miss=candidate(0);
    require(miss.weight==4 && miss.sample.sp.pos[1]==50002 && miss.sample.sp.normal().y==-1,
            "a miss must reconstruct the endpoint from direction and retain inverse PDF");
    samples_.value.sp.set_normal({1,0,0});
    samples_.value.sp.set_position({4,5,6});
    auto hit=candidate(0);
    require(hit.sample.sp.pos[1]==5 && hit.sample.sp.normal().x==1,"keep a real endpoint");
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
    struct { float z{}, w{}; } parameters[6]{};
    bool interleaved{};
    Float3 normal{0,0,1}, diffuse_guide{.2f,.2f,.2f}, specular_guide{};
    struct { float x{}, y{.4f}; } roughness;
    float depth{8.f};
    uint plane_hash{27};
    bool valid{true};
};
bool similar(const Receiver &a,const Receiver &b,Float normal_threshold,Float depth_threshold,
             Float expected_depth,Bool fallback) __SIMILAR__
void depth_guide_test(){
    Receiver a,b;
    auto accepts=[&](float projected_depth=8.f,bool fallback=false){
        return similar(a,b,.8f,.1f,projected_depth,fallback);
    };
    require(accepts(),"identical receivers must reuse");
    a.depth=2.f;
    require(accepts(8.f)&&!accepts(2.f),"the previous-camera predicted depth must control reprojection");
    b.normal={0,0,-1};
    require(!accepts()&&accepts(8.f,true),"geometry fallback must bypass the normal and depth gates");
    b.plane_hash++;
    require(!accepts(8.f,true),"the same geometry fallback cannot cross a private plane branch");
    b=a;b.roughness.y=.99f;
    require(!accepts(2.f,true),"roughness boundary must reject fallback reuse");
    b=a;b.diffuse_guide=make_float3(.8f);
    require(!accepts(2.f,true),"diffuse guide boundary must reject fallback reuse");
    b=a;b.specular_guide=make_float3(.8f);
    require(!accepts(2.f,true),"specular guide boundary must reject fallback reuse");
    b=a;b.valid=false;
    require(!accepts(2.f,true),"invalid history cannot supply a temporal sample");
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
    struct ReSTIRGICameraParam {uint interleave_age_limit{};};
    static constexpr uint GIInterleavePeriod=__PERIOD__;
    bool native=true;
    bool inspecting=false;
    bool native_reblur_enabled()const{return native;}
    uint previous_frame_ = InvalidUI32, previous_jitter_ = InvalidUI32, limit=0;
    void reset() __RESET_HISTORY__
    bool dispatch(uint frame_index, bool reuse, uint jitter, uint neighbors=4, uint age=30) {
        GIParam param;
        param.temporal=reuse; param.camera_jitter=jitter;
        param.history_limit=10; param.N=neighbors; param.max_age=age; param.t_depth=.1f;
        __DISPATCH_HISTORY__
        __INTERLEAVE_GATE__
        limit=camera.interleave_age_limit;
        require(bool(param.interleaved)==bool(limit),"spatial adaptation must follow the queue gate");
        return param.temporal;
    }
};
using GIParam=History::GIParam;
template<class T>using Var=T;
namespace vision::restir_gi {using PTSurfaceView=Receiver;}
__INTERLEAVE_HELPERS__
Receiver stored_receiver(Receiver s) {
    constexpr uint PtInterleavedBit=__INTERLEAVED_BIT__;
    s.interleaved=interleaved_receiver(s);
    __PACK_IDENTITY__
    struct {struct {uint z;} encoded_view;} p{{identity}};
    s.interleaved=false;
    __UNPACK_IDENTITY__
    return s;
}
uint history_mass(const Receiver &surface, uint limit, bool interleaved=true, uint mass=50) {
    GIParam param;
    param.history_limit=limit; param.interleaved=interleaved;
    struct {uint M;} history{mass};
    __HISTORY_CLAMP__
    return history.M;
}
uint search_budget(uint requested, uint M, bool interleaved, bool spatial=true, Receiver surface={}) {
    History::GIParam param;
    param.N=requested; param.spatial=spatial; param.interleaved=interleaved; param.history_limit=10;
    struct { uint M; } input{M};
    __SPATIAL_BUDGET__
    return count;
}
void history_test(){
    Receiver primary;
    primary.plane_hash=1;
    primary.parameters[0].w=.4f;
    primary=stored_receiver(primary);
    require(primary.plane_hash==1,"sampling mode must not change the plane identity");
    require(history_mass(primary,10)==2,"sparse history mass must follow the new path rate");
    require(history_mass(primary,6)==1&&history_mass(primary,18)==3,"scale with the history setting");
    require(history_mass(primary,10,true,1)==1,"never create missing history");
    require(history_mass(primary,10,false)==10,"full-rate history must be unchanged");
    require(search_budget(4,1,true,true,primary)==4&&search_budget(4,2,true,true,primary)==2,
            "spatial maturity must match the temporal cap for sparse draws");
    auto edge=primary;edge.parameters[0].w=.2f;
    edge=stored_receiver(edge);
    edge.parameters[0].w=.199951171875f; // 0.2 stored as binary16
    require(history_mass(edge,10)==2,"material packing must not reclassify an interleaved receiver");
    auto full=primary;full.parameters[4].z=.1f;
    require(history_mass(stored_receiver(full),10)==10,"transmissive receivers trace every frame");
    full=primary;full.parameters[1].w=.8f;
    require(history_mass(stored_receiver(full),10)==10,"metals trace every frame");
    full=primary;full.parameters[0].w=.1f;
    require(history_mass(stored_receiver(full),10)==10,"smooth receivers trace every frame");
    full=primary;full.plane_hash=5;
    require(history_mass(stored_receiver(full),10)==10,"delta prefixes trace every frame");
    require(search_budget(4,9,true)==4,"young reservoirs need the full search");
    require(search_budget(4,10,true)==2,"mature reservoirs use half the budget");
    require(search_budget(3,11,true)==2,"round up odd budgets");
    require(search_budget(4,10,false)==4,"other rendering modes retain the budget");
    require(search_budget(4,10,true,false)==0,"spatial off must stay off");
    History history;
    require(!history.dispatch(0,true,0),"the first frame must start with cold history");
    require(history.dispatch(1,true,0),"the next frame may reuse a matching lattice");
    require(!history.dispatch(3,true,0),"a frame gap must reject history");
    require(!history.dispatch(4,true,1),"changing primary jitter must reject history");
    require(!history.dispatch(5,false,1),"the temporal reuse switch must be respected");
    require(history.dispatch(6,true,1),"consecutive matching frames must resume temporal reuse");
    history.reset();
    require(!history.dispatch(7,true,1),"explicit reset must clear previously accepted history");
    History stagger;
    for(uint frame=0;frame<History::GIInterleavePeriod;++frame){
        stagger.dispatch(frame,true,0);
        require(!stagger.limit,"initial frames must trace full-rate GI");
    }
    require(stagger.dispatch(History::GIInterleavePeriod,true,0)&&stagger.limit==30,"history should allow staggered GI");
    stagger.inspecting=true;
    stagger.dispatch(History::GIInterleavePeriod+1,true,0);
    require(!stagger.limit,"debugger needs unpermuted pixels");
    stagger.inspecting=false;
    stagger.dispatch(100,true,0);require(!stagger.limit,"a gap requires a fresh path");
    stagger.dispatch(101,false,0);require(!stagger.limit,"temporal off requires a fresh path");
    stagger.dispatch(102,true,0,0);require(!stagger.limit,"no neighbors requires a fresh path");
    stagger.dispatch(103,true,0,4,1);require(!stagger.limit,"short-lived history requires a fresh path");
    stagger.native=false;
    stagger.dispatch(104,true,0);require(!stagger.limit,"non-REBLUR rendering must stay full rate");
    stagger.native=true;
    stagger.dispatch(105,true,1);stagger.dispatch(106,true,1);
    require(!stagger.limit,"jittered samples must stay full rate");
    stagger.dispatch(107,true,0);require(!stagger.limit,"lattice change must trace a fresh path");
    stagger.dispatch(108,true,0);require(stagger.limit==30,"compatible history must resume");
    stagger.reset();stagger.dispatch(109,true,0);require(!stagger.limit,"reset must trace a fresh path");
    std::cout<<"PASS ReSTIR GI frame continuity, camera sampling lattice, temporal switch and reset\n";
}
int main(int argc,char**argv){
    try{
        require(argc==2,"choose analytical fixture");std::string which=argv[1];
        if(which=="proposal")proposal_test::check();
        else if(which=="codec")codec_test();else if(which=="jacobian")jacobian_test();
        else if(which=="gain")gain_test();else if(which=="mis")mis_test();
        else if(which=="depth")depth_guide_test();else if(which=="history")history_test();
        else if(which=="reuse_pixel")reuse_pixel_test::check();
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
    result = HEADER.with_name('restir_gi_candidate.h').read_text(encoding='utf-8-sig')
    program = program.replace('__CANDIDATE_RESULT__', _struct(result, 'CandidateTraceResult'))
    candidate = body(source, 'ReSTIRGIReservoirVar ReSTIRGI::candidate(')[1]
    # Exercise the actual proposal and endpoint logic before normal / radiance quantization.
    load = candidate[:candidate.index('Uint2 encoded =')] + candidate[candidate.index('r.weight = 1.f /'):]
    program = program.replace('__CANDIDATE_LOAD__', load)
    program = program.replace('__SIMILAR__', body(source, 'Bool ReSTIRGI::similar(')[1])
    program = program.replace('__REUSE_PIXEL__', ''.join(body(source, 'Uint2 reuse_pixel(')))
    common = (HEADER.parent.parent / 'common.h').read_text(encoding='utf-8-sig')
    program = program.replace('__RESERVOIR_HISTORY__', body(common, 'class ReservoirHistory')[1])
    program = program.replace('__GI_PARAM__', _struct(header, 'GIParam'))
    period = source.split('constexpr uint GIInterleavePeriod = ', 1)[1].split(';', 1)[0]
    program = program.replace('__PERIOD__', period)
    program = program.replace('__INTERLEAVE_HELPERS__', source[source.index('constexpr uint GIInterleavePeriod = '):source.index('float3 unpack_gi_normal_host')])
    pt = (HEADER.parent / 'restir_gi_pt.h').read_text(encoding='utf-8-sig')
    program = program.replace('__INTERLEAVED_BIT__', pt.split('constexpr uint PtInterleavedBit = ', 1)[1].split(';', 1)[0])
    program = program.replace('__PACK_IDENTITY__', pt[pt.index('Uint identity ='):pt.index('p.encoded_view =')])
    program = program.replace('__UNPACK_IDENTITY__', pt[pt.index('s.plane_hash = p.encoded_view'):pt.index('s.valid = (p.encoded_view')])
    temporal = body(source, 'void ReSTIRGI::compile_temporal(')[1]
    program = program.replace('__HISTORY_CLAMP__', temporal[temporal.index('history.M = min('):temporal.index('history.age +=')])
    spatial = body(source, 'void ReSTIRGI::compile_spatial(')[1]
    program = program.replace('__SPATIAL_BUDGET__', spatial[spatial.index('Uint count ='):spatial.index('auto neighbor_pixel')].replace('$if', 'if'))
    dispatch = body(source, 'CommandBatch ReSTIRGI::dispatch(')[1]
    program = program.replace('__DISPATCH_HISTORY__', dispatch[dispatch.index('bool history_valid'):dispatch.index('const char *stage_profile')])
    program = program.replace('__INTERLEAVE_GATE__', dispatch[dispatch.index('ReSTIRGICameraParam camera;'):dispatch.index('const float4x4 world_to_camera')])
    program = program.replace('__RESET_HISTORY__', body(source, 'void ReSTIRGI::reset_history(')[1])
    program = program.replace('__STORAGE__', _struct(header, 'ReSTIRGIStorage'))
    program = program.replace('__RESERVOIR__', _struct(header, 'ReSTIRGIReservoir'))
    compiler = shutil.which('g++') or shutil.which('clang++')
    if not compiler:
        raise SkipTest('ReSTIR GI analytical CPU tests require g++ or clang++')
    TEMP.mkdir(parents=True, exist_ok=True)
    directory = tempfile.TemporaryDirectory(prefix='production-', dir=TEMP)
    path = Path(directory.name)
    cpp, binary = path / 'native_math.cpp', path / 'native_math.exe'
    cpp.write_text(program, encoding='utf-8')
    result = subprocess.run([compiler, '-std=c++20', '-O0', str(cpp), '-o', str(binary)],
                            capture_output=True, text=True)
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


def test_restir_gi_final_mis_partition_and_clamp_boundaries():
    _run('mis')


def test_restir_gi_temporal_depth_guide_uses_the_receiver_guide_domain():
    _run('depth')

def test_restir_gi_temporal_lattice_and_reset():
    _run('history')


def test_restir_gi_spatial_pixel_permutation_and_padded_workgroups():
    _run('reuse_pixel')


if __name__ == '__main__':
    try:
        for fixture in ('codec', 'jacobian', 'proposal', 'gain', 'mis', 'depth', 'history', 'reuse_pixel'):
            _run(fixture)
    except SkipTest as reason:
        print(reason)
        raise SystemExit(77)
