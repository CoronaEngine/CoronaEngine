#include <nlohmann/json.hpp>
// 端到端：注册函数 → 启动解释器 → 经 nanobind 派发调用，校验转换与错误路径。
//
// 使用独立 Python 模块测试真实的宿主反射表和自动绑定。

#include <Python.h>
#include "../../reflection_ping.h"
#include <host/plugin_host/plugin_host.h>
#include <plugin_runtime.h>
#include <services/host_services/input_queue.h>
#include <nanobind/nanobind.h>

#include <cstdio>
#include <string>

#include "dynamic_bindings.h"

extern "C" PyObject* PyInit_CoronaEngine();

namespace fixtures {
enum class Direction : int { Reverse = -1, Stopped = 0, Forward = 4 };
Direction change_direction(Direction direction) { return direction; }
struct Rate { int value = 12; };
struct Schedule { std::vector<std::optional<Rate>> rates; };
}  // namespace fixtures

namespace {

struct Counter {
    int value{};
    int read() const { return value; }
    void write(int n) { value = n; }
    int add(int n) { return value += n; }
};
struct Point {
    int x;
};
using Groups = std::map<std::string, std::vector<std::optional<Point>>>;
struct Drawing {
    Groups groups;
};
enum class Mode : int32_t { Back = -1,
                            Forward = 1 };
std::shared_ptr<Counter> counter = std::make_shared<Counter>();

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

}  // namespace

int main() {
    using namespace Corona::Reflection;

    Corona::Host::PluginContext plugin_context("dynamic-test");
    plugin_environment environment{};
    environment.header.size = sizeof(environment);
    environment.header.version = ABI_VERSION;
    auto invalid_host = *plugin_context.api();
    invalid_host.header.version = 1;
    check(!Corona::Script::Python::Plugin::install_host_api(
              &invalid_host, plugin_context.token(), &environment),
          "legacy host API rejected");
    invalid_host.header = {sizeof(struct_header), ABI_VERSION};
    check(!Corona::Script::Python::Plugin::install_host_api(
              &invalid_host, plugin_context.token(), &environment),
          "truncated host API rejected");
    check(Corona::Script::Python::Plugin::install_host_api(
              plugin_context.api(), plugin_context.token(), &environment),
          "install plugin host API");
    struct RuntimeGuard {
        ~RuntimeGuard() { Corona::Script::Python::Plugin::uninstall_host_api(); }
    } runtime_guard;

    auto& registry = runtime_registry();
    auto ping = Corona::Tests::register_ping(registry);
    check(ping.ok(), "register host ping");
    Registration batch{Access::Api};
    batch.reflect<&fixtures::change_direction>();
    batch.reflect("demo.schedule", +[](const fixtures::Schedule& schedule) { return schedule; }).param("schedule");
    batch.function("sum", +[](std::int64_t a, std::int64_t b) { return a + b; }).param("a").param("b", std::int64_t{10});
    batch.function("echo_unsigned", +[](std::uint64_t n) { return n; }).param("n");
    batch.enumeration<Mode>("demo.Mode").value("Back", Mode::Back).value("Forward", Mode::Forward);
    batch.value_type<Point>("demo.Point").field("x", &Point::x).meta("unit", "px");
    batch.value_type<Drawing>("demo.Drawing")
        .field("groups", &Drawing::groups);
    batch.function("demo.drawing", +[](const Groups& groups) { return Drawing{groups}; })
        .param("groups");
    batch.function("demo.maybe", +[](std::optional<int> n) { return n; })
        .param("n", Value(std::optional<int>{7}));
    batch.object_type<Counter>("demo.Counter")
        .property("value", &Counter::read, &Counter::write)
        .property("current", &Counter::read)
        .method("add", &Counter::add).param("n", 1)
        .method("read", &Counter::read).on_current_thread()
        .method("hidden", &Counter::read).internal();
    using Counters = std::vector<std::weak_ptr<Counter>>;
    batch.function("demo.counters", +[] { return Counters{counter}; });
    batch.function("demo.first", +[](const Counters& rows) -> std::optional<std::weak_ptr<Counter>> {
        if (rows.empty()) return std::nullopt;
        return rows.front();
    }).param("rows");
    batch.function("demo.counter", +[] { return runtime_registry().observe(std::weak_ptr(counter)); });
    batch.function("demo.point", +[](int x) { return Point{x}; }).param("x");
    batch.function("demo.copy", +[](Point p) { return p; }).param("p");
    batch.function("demo.nested.mode", +[](Mode m) { return m; }).param("mode", Mode::Back).meta("group", "test");
    batch.function("demo.mix", +[](int a, int b) { return a + b; }).param("a", 8).param("b");
    batch.function("demo.escaped", +[](int a) { return a; }).param("class");
    batch.function("demo.data", +[](Data value) { return value; }).param("value");
    auto functions = registry.commit(std::move(batch));
    check(functions.ok(), "register sum");
    if (!functions.ok()) return 1;

    check(PyImport_AppendInittab("CoronaEngine", &PyInit_CoronaEngine) == 0, "register module");
    Py_Initialize();

    Corona::Host::InputEvent key_event;
    key_event.kind = "keyDown";
    key_event.code = "KeyZ";
    key_event.scancode = "W";
    key_event.scancode_id = 26;
    key_event.timestamp_ns = 123;
    key_event.modifier_mask = 1;
    key_event.source = "sdl";
    Corona::Host::enqueue_input_event(key_event);
    Corona::Host::InputEvent commit;
    commit.kind = "text";
    commit.text = "你好";
    Corona::Host::enqueue_input_event(commit);
    check(PyRun_SimpleString(R"PY(
import CoronaEngine as ce
import inspect
index = ce.__reflection__["functions"]
assert index["input.take"] is ce.input.take
assert index["log.info"] is ce.log.info
assert ce.input.take.__metadata__["editor"] is False
private = {"should_stop", "script_command", "python_runtime_phase", "publish_ui_rpc_endpoint", "script_succeeded"}
assert private <= vars(ce._context).keys()
assert private.isdisjoint(index) and private.isdisjoint(vars(ce))
rgba = inspect.signature(ce.input.set_mouse_mode).parameters["rgba"]
assert rgba.annotation is bytes and rgba.default == b""
assert ce._context.should_stop() is False
assert ce._context.script_command() is None
assert ce.input_take is ce.input.take and ce.send_log is ce.log.write
ce.log.info("automatic binding smoke")
ce.input.set_mouse_mode(relative=True)
try:
    ce.input.set_mouse_mode(rgba="abcd", width=1, height=1)
    raise AssertionError("Unicode cursor data accepted")
except TypeError:
    pass
ce.input.set_mouse_mode(False, True, False, "default", b"\x00\xff\x00\xff", 1, 1, 0, 0)
try:
    ce.input.set_mouse_mode(False, True, False, "default", b"\x00", 1, 1, 0, 0)
    raise AssertionError("malformed cursor accepted")
except ValueError:
    pass
ce.input.set_mouse_mode(rgba=b"\x00\xff\x00\xff", width=1, height=1)
)PY") == 0, "reflected input and runtime context");
    const auto custom = Corona::Host::game_mouse();
    check(custom->rgba == std::vector<unsigned char>{0, 255, 0, 255}, "binary cursor round trip");
    check(PyRun_SimpleString(R"PY(
ce.input.set_text_enabled(True)
ce.input_mouse(False, True, True, "pointer", b"", 0, 0, 0, 0)
ce.input_warp(11.0, 22.0)
key, commit = ce.input.take()
stats = ce.input.stats()
assert stats["events_received"] >= 2 and stats["events_processed"] >= 2
assert stats["queue_size"] == 0 and stats["capacity"] >= stats["queue_peak"] >= 2
assert stats["latency_ms"] >= 0
assert (key["code"], key["scancode"], key["scancode_id"]) == ("KeyZ", "W", 26)
assert key["timestamp_ns"] == 123 and key["modifier_mask"] == 1 and key["source"] == "sdl"
assert commit["kind"] == "text" and commit["text"] == "你好"
)PY") == 0, "native input payload");
    auto mouse = Corona::Host::game_mouse();
    check(mouse->confined && mouse->cursor == "pointer" && !mouse->relative, "mouse settings");
    auto warp = Corona::Host::take_mouse_warp();
    check(warp && warp->first == 11 && warp->second == 22 && !Corona::Host::take_mouse_warp(), "one-shot warp");
    check(Corona::Host::game_text_input(), "enable text input");
    check(PyRun_SimpleString("ce.input_text(False)") == 0, "disable text input");
    check(!Corona::Host::game_text_input(), "text input stopped");

    check(PyRun_SimpleString(R"py(
import CoronaEngine as ce
import inspect
assert not hasattr(ce, "dynamic_call") and not hasattr(ce, "dynamic_functions")
bindings = ce.__reflection__["functions"]
assert bindings["ping"] is ce.ping and ce.ping("hi") == "pong: hi"
assert ce.ping("a\x00b") == "pong: a\x00b"
assert ce.sum(5) == ce.sum(5, None) == 15
assert ce.echo_unsigned(2**64 - 1) == 2**64 - 1
for invalid in (lambda: ce.ping(), lambda: ce.sum("5")):
    try:
        invalid()
    except (TypeError, ValueError):
        pass
    else:
        raise AssertionError("invalid arguments accepted")
assert ce.demo.mix(b=3) == 11
assert ce.demo.escaped(arg0=9) == 9
for invalid in (lambda: ce.sum(), lambda: ce.sum(1, 2, 3), lambda: ce.sum(1, a=2),
                lambda: ce.sum(1, x=2), lambda: ce.demo.mix(1, 2)):
    try:
        invalid()
    except TypeError:
        pass
    else:
        raise AssertionError("invalid argument layout accepted")
assert inspect.signature(ce.demo.mix).parameters['b'].kind is inspect.Parameter.KEYWORD_ONLY
nested = {"x\x00y": [None, True, 2**64-1, -3, 1.25, "a\x00b", {}, []]}
assert ce.demo.data(nested) == nested
try:
    ce.demo.data({42: "bad key"})
except (TypeError, ValueError):
    pass
else:
    raise AssertionError("non-string map key silently coerced")
assert ce.change_direction(arg0=ce.Direction.Reverse) is ce.Direction.Reverse
assert ce.Direction.Forward.value == 4
assert list(inspect.signature(ce.change_direction).parameters) == ["arg0"]
assert ce.Rate().value == 12
plan = ce.Schedule(rates=[None, ce.Rate(value=7)])
assert ce.demo.schedule(plan).rates[1].value == 7
assert ce.Schedule().rates == [] and ce.Rate().value == 12
assert list(inspect.signature(ce.Schedule).parameters) == ["rates"]
try:
    ce.Rate(unknown=3)
    assert False
except TypeError:
    pass
assert hasattr(ce.demo, 'Counter'), 'missing generated object class'
assert ce.sum(b=3, a=4) == 7 and ce.sum(3) == 13
assert inspect.signature(ce.sum).parameters['b'].default == 10
assert inspect.signature(ce.sum).return_annotation is int
f = ce.demo.nested.mode
assert f.__metadata__['group'] == 'test'
assert inspect.signature(f).parameters['mode'].default is ce.demo.Mode.Back
assert ce.demo.Mode.Back.value == -1
assert ce.demo.Mode.__reflection__["underlying_type"] == "int32"
assert ce.demo.Point.__reflection__["kind"] == "structure"
assert ce.demo.Counter.__reflection__["kind"] == "object"
assert ce.sum.__reflection__["parameter_types"] == ("int64", "int64")
assert ce.echo_unsigned.__reflection__["return_type"] == "uint64"
assert ce.sum.__reflection__["owner"] is None
assert not ce.sum.__reflection__["is_variadic"]
assert f.__reflection__["return_type"] == "demo.Mode"
assert ce.demo.Counter.read.__reflection__["is_const"]
assert ce.demo.Counter.read.__reflection__["thread_bound"]
assert not ce.demo.Counter.add.__reflection__["is_const"]
assert not ce.demo.Counter.add.__reflection__["thread_bound"]
assert ce.demo.Counter.add.__reflection__["owner"] == "demo.Counter"
field = ce.demo.Point.x
assert field.__reflection__["kind"] == "field" and field.__reflection__["type"] == "int32"
assert field.__reflection__["writable"] and field.__metadata__["unit"] == "px"
assert ce.demo.Counter.current.__reflection__["kind"] == "property"
assert not ce.demo.Counter.current.__reflection__["writable"]
assert ce.demo.Counter.value.__reflection__["owner"] == "demo.Counter"
assert inspect.signature(ce.demo.Counter.value.fset).parameters["value"].annotation is int
try:
    ce.sum.__reflection__["is_const"] = True
except TypeError:
    pass
else:
    raise AssertionError("mutable reflection descriptor")
assert f() is ce.demo.Mode.Back and f(mode=ce.demo.Mode.Forward) is ce.demo.Mode.Forward
p = ce.demo.point(x=4)
assert isinstance(p, ce.demo.Point) and p.x == 4
registry_id, point_id = ce.demo.Point.__reflection_id__
assert registry_id and point_id
assert ce.demo.copy.__reflection_id__[0] == registry_id
assert ce.demo.Counter.add.__reflection_id__[0] == registry_id
assert ce._reflection["classes"][(registry_id, point_id)] is type(p)
# A foreign registration with the same serial must not inherit Point's identity.
from types import ModuleType
foreign_id = (registry_id + 1, point_id)
foreign = ModuleType("foreign")
ce._reflection["_build"](foreign, [
    dict(id=foreign_id, name="Point", kind="structure", metadata={}, members=[], methods=[])
], [], {}, ce._reflection["classes"])
assert foreign.Point is not type(p) and foreign.Point.__reflection_id__ == foreign_id
assert ce.demo.maybe() == 7 and ce.demo.maybe(None) is None and ce.demo.maybe(0) == 0
assert inspect.signature(ce.demo.maybe).parameters["n"].default == 7
assert inspect.signature(ce.demo.maybe).return_annotation == int | None
shape = dict[str, list[ce.demo.Point | None]]
assert ce.demo.Drawing.__annotations__["groups"] == shape
assert inspect.signature(ce.demo.drawing).parameters["groups"].annotation == shape
drawing = ce.demo.drawing({"a": [p, None], "empty": []})
assert drawing.groups["a"][0].x == 4 and drawing.groups["a"][1] is None
assert drawing.groups["empty"] == []
drawing.groups = {"b": [None, p]}
assert drawing.groups["b"][1].x == 4
assert bindings["demo.drawing"]({"k": [p]}).groups["k"][0].x == 4
for bad in ({"a": [42]}, {"a": [ce.demo.Mode.Back]}, {"a": None}, [], {"a": [None, "wrong"]}):
    try:
        drawing.groups = bad
    except (TypeError, ValueError):
        pass
    else:
        raise AssertionError("invalid nested value accepted")
    assert drawing.groups["b"][1].x == 4
q = ce.demo.copy(p)
p.x = 7
assert q.x == 4 and bindings["demo.copy"](p).x == 7
obj = ce.demo.counter()
assert isinstance(obj, ce.demo.Counter) and not hasattr(obj, 'hidden')
assert inspect.signature(ce.demo.first).return_annotation == ce.demo.Counter | None
assert ce.demo.first([]) is None
refs = ce.demo.counters()
assert len(refs) == 1 and isinstance(refs[0], ce.demo.Counter)
try:
    ce.demo.first([p])
except (TypeError, ValueError):
    pass
else:
    raise AssertionError("struct accepted as object")
ce.demo.first(refs).value = 8
assert obj.value == 8
assert obj.add() == 9 and obj.add(n=3) == 12 and obj.current == 12
try:
    obj.current = 0
except AttributeError:
    pass
else:
    raise AssertionError('wrote read-only property')
assert ce.__reflection__["functions"]["sum"] is ce.sum
assert ce.__reflection__["functions"]["demo.point"] is ce.demo.point
try:
    ce.__reflection__["functions"]["sum"] = None
except TypeError:
    pass
else:
    raise AssertionError("writable reflection index")
old_sum = ce.sum
)py") == 0,
          "reflected Python types, methods and signatures");
    Corona::Script::Python::refresh_dynamic_bindings();
    check(PyRun_SimpleString(R"py(
assert isinstance(obj, ce.demo.Counter) and isinstance(p, ce.demo.Point)
assert f() is ce.demo.Mode.Back
assert ce.demo.Point.x.fget.__metadata__["unit"] == "px"
assert field.__reflection__ == ce.demo.Point.x.__reflection__
assert obj.read() == 12
assert ce.demo.copy(p).x == 7
)py") == 0,
          "preserve registered type identity on refresh");
    counter.reset();
    check(PyRun_SimpleString(R"py(
try:
    ce.demo.first(refs)
except ReferenceError:
    pass
else:
    raise AssertionError("expired collection input")
try:
    refs[0].value
except ReferenceError:
    pass
else:
    raise AssertionError("collection kept object alive")
try:
    obj.value
except ReferenceError:
    pass
else:
    raise AssertionError('expired weak reference')
)py") == 0,
          "expired object is rejected");
    functions.reset();
    Corona::Script::Python::refresh_dynamic_bindings();
    check(PyRun_SimpleString(R"py(
assert not hasattr(ce, 'sum') and not hasattr(ce, 'demo')
assert 'sum' not in ce.__reflection__['functions']
assert ce.ping('ok') == 'pong: ok'
)py") == 0,
          "remove stale globals and namespaces");
    Registration replacement{Access::Api};
    replacement.function("sum", +[] { return 42; });
    auto new_functions = registry.commit(std::move(replacement));
    check(new_functions.ok(), "re-register same name");
    Corona::Script::Python::refresh_dynamic_bindings();
    check(PyRun_SimpleString(R"py(
assert ce.sum() == 42
assert ce.__reflection__["functions"]["sum"] is ce.sum
assert old_sum.__reflection_id__ != ce.sum.__reflection_id__
assert ce.__reflection__["functions"]["sum"] is ce.sum and bindings["sum"] is old_sum
try:
    old_sum(1)
except ValueError:
    pass
else:
    raise AssertionError('old function silently rebound')
)py") == 0,
          "cached functions remain bound to registration IDs");
    if (g_failures == 0) {
        std::printf("PythonDynamicBindingTests: all checks passed\n");
    }
    // 不调用 Py_Finalize：nanobind 对象在解释器收尾阶段的析构顺序没有保证。
    return g_failures == 0 ? 0 : 1;
}
