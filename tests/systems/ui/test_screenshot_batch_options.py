"""Run the production V8 screenshot reader against boundary-value inputs."""
from pathlib import Path
import subprocess

from tests.toolchain import find_compiler


def test_screenshot_batch_options():
    root = Path(__file__).resolve().parents[3]
    source = (root / 'src/systems/ui/cef/cef_v8_binding.cpp').read_text(encoding='utf-8')
    start = source.index('bool read_screenshot(')
    reader = source[start:source.index('\n}', start) + 2]
    output = root / '.workspace/tmp/screenshot-batch-options'
    output.mkdir(parents=True, exist_ok=True)
    cpp, exe = output / 'test.cpp', output / 'test.exe'
    cpp.write_text(r'''
#include <cassert>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
struct Text : std::string {
    using std::string::string;
    std::string ToString() const { return *this; }
};
struct Value {
    enum Kind { Object, String, Number, Boolean } kind;
    Text text;
    double number{};
    std::map<std::string, std::shared_ptr<Value>> fields;
    bool IsString() const { return kind == String; }
    bool IsInt() const { return false; }
    bool IsUInt() const { return false; }
    bool IsDouble() const { return kind == Number; }
    Text GetStringValue() const { return text; }
    double GetDoubleValue() const { return number; }
    bool HasValue(const char* key) const { return fields.contains(key); }
    std::shared_ptr<Value> GetValue(const char* key) const {
        auto it = fields.find(key); return it == fields.end() ? nullptr : it->second;
    }
};
using CefV8ValueList = std::vector<std::shared_ptr<Value>>;
auto object() { return std::make_shared<Value>(Value{Value::Object}); }
auto text(const char* s) { auto v=std::make_shared<Value>(Value{Value::String}); v->text=s; return v; }
auto number(double n) { auto v=std::make_shared<Value>(Value{Value::Number}); v->number=n; return v; }
bool object_keys(const std::shared_ptr<Value>& object, std::initializer_list<const char*> allowed) {
    if (!object || object->kind != Value::Object) return false;
    for (auto& [key, _] : object->fields) {
        bool found=false; for (auto name : allowed) if (key==name) found=true;
        if (!found) return false;
    }
    return true;
}
struct SceneRequest {
    std::optional<std::string> archive_session;
    struct { std::string scene,camera_id; std::optional<std::string> path;
        unsigned render_frames{},warmup_frames{},timeout_seconds{120}; std::string timings_path;
    } screenshot;
};
READER
int main() {
    auto options=object(); options->fields["archive_session"]=text("session");
    CefV8ValueList args{text("scene"), text("camera"), options};
    auto accepts=[&] { SceneRequest request; return read_screenshot(args,request); };
    assert(accepts()); // Existing interactive screenshot remains valid.
    options->fields["render_frames"]=number(20000);
    assert(!accepts()); // A batch may not invoke a save dialog.
    options->fields["path"]=text("image.png");
    options->fields["warmup_frames"]=number(0);
    options->fields["timings_path"]=text("frames.csv");
    options->fields["timeout_seconds"]=number(7200);
    SceneRequest valid; assert(read_screenshot(args,valid));
    assert(valid.screenshot.render_frames==20000 && valid.screenshot.warmup_frames==0);
    assert(valid.screenshot.timings_path=="frames.csv" && valid.screenshot.timeout_seconds==7200);
    for(double n : {-1.,0.,1.5,1000001.,std::numeric_limits<double>::infinity(),std::nan("")}) {
        options->fields["render_frames"]=number(n); assert(!accepts());
    }
    options->fields["render_frames"]=std::make_shared<Value>(Value{Value::Boolean}); assert(!accepts());
    options->fields.erase("render_frames"); assert(!accepts());
    options->fields["render_frames"]=number(1);
    for(double n : {0.,-1.,1.5,86401.,std::nan("")}) {
        options->fields["timeout_seconds"]=number(n); assert(!accepts());
    }
    options->fields["timeout_seconds"]=number(86400); assert(accepts());
    options->fields["warmup_frames"]=number(-1); assert(!accepts());
    options->fields["warmup_frames"]=number(0);
    options->fields["path"]=text(""); assert(!accepts());
    options->fields["path"]=text("image.png");
    options->fields["timings_path"]=text(""); assert(!accepts());
    options->fields["timings_path"]=text("frames.csv");
    options->fields["unknown"]=number(1); assert(!accepts());
}
'''.replace('READER', reader), encoding='utf-8')
    compiler = find_compiler()
    assert compiler, 'A C++ compiler is required for screenshot argument validation'
    subprocess.run([compiler, '-std=c++20', str(cpp), '-o', str(exe)], check=True, capture_output=True, text=True)
    subprocess.run([str(exe)], check=True, capture_output=True, text=True)
