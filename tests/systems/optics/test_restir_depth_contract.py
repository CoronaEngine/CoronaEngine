"""Public ReSTIR depth API; PT zero-depth preserved."""
from pathlib import Path
import json
import re
from unittest import SkipTest
from _restir_cpu import ROOT, body, compile_run

API_CPP = r'''

#include <nlohmann/json.hpp>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
using DataWrap=nlohmann::json;using uint=unsigned;
#define OC_ERROR_IF(condition,message) do{if(condition)throw std::runtime_error(message);}while(false)
template<class T>struct Param{T value;T hv()const{return value;}Param&operator=(T v){value=v;return*this;}};
struct Stream{template<class T>Stream&operator<<(T){return*this;}};
int synchronize(){return 0;}int commit(){return 0;}
struct Pipeline{Stream&stream(){static Stream s;return s;}};
Pipeline*pipeline(){static Pipeline p;return&p;}
struct Resource{int device(){return 0;}};
struct Geometry{int bindless_array(){return 0;}Resource*gpu_resource(){static Resource r;return&r;}};
struct Scene{Geometry&geometry(){static Geometry g;return g;}};
Scene scene(){return{};}
namespace Global{struct SceneGpuContextScope{SceneGpuContextScope(int,int){}};}
struct Node{DataWrap data={{"max_recursion",5u},{"M_light",10u},{"open",true}};
    DataWrap settings()const{return data;}bool open()const{return data["open"].get<bool>();}
    bool set_settings(const DataWrap& d){data=d;return false;}void compile(){}};
class Harness {
public:
    Param<uint> max_depth_{16},min_depth_{5};Param<float>rr_threshold_{1};uint apply_count=0;
    bool restir_di_needs_compile_=false;
    std::shared_ptr<Node>di_settings_=std::make_shared<Node>(),indirect_=std::make_shared<Node>();
    DataWrap scene_restir_settings_;
    explicit Harness(uint depth){max_depth_=depth;__CONSTRUCTOR__ indirect_->data["resolution_divisor"]=2u; scene_restir_settings_=settings();}
    void update_data(){apply_count++;}void upload_immediately(){}
    DataWrap illumination_settings()const __ILLUMINATION_SETTINGS__
    static bool merge_illumination_setting(DataWrap& candidate,const std::string& key,const DataWrap& value) __COMMON_MERGE__
    void apply_illumination_settings(const DataWrap&candidate) __COMMON_APPLY__
    static bool merge_restir_settings(DataWrap& settings,const DataWrap& overrides) __RT_MERGE__
    DataWrap settings()const __SETTINGS__
    bool set_settings(const DataWrap& overrides) __SETTER__
};
void require(bool ok,const char*msg){if(!ok)throw std::runtime_error(msg);}
int main(){
    Harness h(16);
    require(h.max_depth_.hv()==15&&h.settings()["max_depth"]==16,"Constructor/getter public total-depth mismatch");
    require(!h.set_settings({{"max_depth",16},{"min_depth",5},{"rr_threshold",1}}),"Identical public settings should be no-op");
    require(h.set_settings({{"indirect",{{"resolution_divisor",1}}}}),"Full GI should be selectable");
    for(auto bad:{0,3})
        require(!h.set_settings({{"indirect",{{"resolution_divisor",bad}}}}),"Invalid GI divisor accepted");
    require(h.settings()["indirect"]["resolution_divisor"]==1,"Invalid GI divisor mutated settings");
    for(uint depth=1;depth<=128;++depth){
        h.set_settings({{"max_depth",depth}});
        require(h.max_depth_.hv()==depth-1&&h.settings()["max_depth"]==depth,"Setter/getter failed total-to-suffix roundtrip");
        require(h.min_depth_.hv()==5&&h.rr_threshold_.hv()==1,"Unrelated RR/depth setting changed");
    }
    h.set_settings({{"max_depth",16},{"direct",{{"M_light",2}}}});
    const auto before=h.settings();const auto writes=h.apply_count;
    for(const auto& bad:std::vector<DataWrap>{0,-1,129,1.5,"16",true}){
        require(!h.set_settings({{"max_depth",bad},{"direct",{{"M_light",1}}}}),"Invalid RT depth accepted");
        require(h.settings()==before&&h.apply_count==writes,"Rejected request changed live state");
    }
    require(h.set_settings({{"max_depth",1}})&&h.max_depth_.hv()==0&&h.settings()["max_depth"]==1,"RT depth one underflowed");
    bool rejected=false;try{Harness zero(0);}catch(const std::runtime_error&){rejected=true;}
    require(rejected,"Zero constructor depth must be rejected before unsigned subtraction");
    DataWrap pt={{"max_depth",16u},{"min_depth",5u},{"rr_threshold",1.f}};
    require(Harness::merge_illumination_setting(pt,"max_depth",0)&&pt["max_depth"]==0,"PT zero-depth validation contract changed");
    require(Harness::merge_illumination_setting(pt,"max_depth",128)&&pt["max_depth"]==128,"PT maximum-depth contract changed");
    std::cout<<"PASS 128 total-depth roundtrips, no-op16/5/1, six atomic rejections, RT1/0 constructor, PT0/128\n";
}
'''

def _json_include():
    commands_path = ROOT/'cmake-build-relwithdebinfo/compile_commands.json'
    if commands_path.exists():
        commands = json.loads(commands_path.read_text(encoding='utf-8'))
        for command in commands:
            for include in re.findall(r'(?:-external:I|-I)(?:"([^"]+)"|([^ ]+))', command.get('command', '')):
                path = Path(include[0] or include[1])
                if (path/'nlohmann/json.hpp').is_file():
                    return path
    raise SkipTest('Depth API harness requires the configured nlohmann/json.hpp dependency')


def test_public_total_depth_api_roundtrip_and_atomic_rejection():
    source = (ROOT/'src/vision/render_core/integrator/rt.cpp').read_text(encoding='utf-8')
    base = (ROOT/'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8')
    replacements = {
        '__CONSTRUCTOR__': body(source, 'explicit RealTimeIntegrator(')[1],
        '__RT_MERGE__': body(source, 'static bool merge_restir_settings(')[1],
        '__SETTINGS__': body(source, 'DataWrap settings() const override')[1],
        '__SETTER__': body(source, 'bool set_settings(const DataWrap &overrides)')[1],
        '__ILLUMINATION_SETTINGS__': body(base, 'DataWrap IlluminationIntegrator::illumination_settings(')[1],
        '__COMMON_MERGE__': body(base, 'bool IlluminationIntegrator::merge_illumination_setting(')[1],
        '__COMMON_APPLY__': body(base, 'void IlluminationIntegrator::apply_illumination_settings(')[1]}
    program = API_CPP
    for key, value in replacements.items():
        program = program.replace(key, value)
    compile_run(program, 'depth-api', [_json_include()])


def test_shared_restir_validator_matches_public_total_depth_range():
    program = r'''
#include <nlohmann/json.hpp>
#include "src/systems/common/vision_restir_settings.h"
#include <iostream>
#include <stdexcept>
#include <vector>
using Json = nlohmann::json;
int main() {
    using Corona::Systems::Vision::validate_restir_settings;
    for (unsigned depth = 1; depth <= 128; ++depth) {
        if (!validate_restir_settings(Json{{"max_depth", depth}}).empty())
            throw std::runtime_error("valid total depth rejected by public validator");
    }
    for (const Json& depth : std::vector<Json>{0, -1, 129, 1.5, "16", true}) {
        if (validate_restir_settings(Json{{"max_depth", depth}}).empty())
            throw std::runtime_error("invalid total depth accepted by public validator");
    }
    std::cout << "PASS public ReSTIR validator: 128 valid depths and six rejections\n";
}
'''
    compile_run(program, 'depth-public-validator', [ROOT, _json_include()])
