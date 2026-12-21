// 端到端：注册函数 → 启动解释器 → 经 nanobind 派发调用，校验转换与错误路径。
//
// 这里不 import 模块：模块入口编译在 UI 目标里、运行需要 CEF 运行时。派发逻辑与模块的
// dynamic_call 是同一个函数，所以覆盖到的是真实路径。

#include <services/dynamic_binding/dynamic_binding.h>
#include "dynamic_bindings.h"

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>

#include <Python.h>

#include <cstdio>
#include <string>

namespace nb = nanobind;

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

}  // namespace

int main() {
    using namespace Corona::DynamicBinding;

    DynamicFuncDesc ping;
    ping.name = "ping";
    ping.params = {param<std::string>("message")};
    ping.callback = [](const DynamicArgs& args) {
        return DynamicValue{std::string{"pong: "} + std::get<std::string>(args[0])};
    };
    check(register_dynamic_function(std::move(ping)), "register ping");

    DynamicFuncDesc sum;
    sum.name = "sum";
    sum.params = {param<std::int64_t>("a"), param<std::int64_t>("b", std::int64_t{10})};
    sum.callback = [](const DynamicArgs& args) {
        return DynamicValue{std::get<std::int64_t>(args[0]) + std::get<std::int64_t>(args[1])};
    };
    check(register_dynamic_function(std::move(sum)), "register sum");

    Py_Initialize();

    Corona::Script::Python::call_dynamic;

    // 字符串往返。
    {
        auto result = Corona::Script::Python::call_dynamic(
            "ping", nb::make_tuple(nb::str("hi")));
        check(nb::cast<std::string>(result) == "pong: hi", "string round trip");
    }

    // 默认值：只传 a，b 补 10。
    {
        auto result = Corona::Script::Python::call_dynamic(
            "sum", nb::make_tuple(nb::int_(5)));
        check(nb::cast<std::int64_t>(result) == 15, "optional argument default");
    }

    // 缺必填参数必须抛。
    {
        bool threw = false;
        try {
            (void)Corona::Script::Python::call_dynamic("ping", nb::make_tuple());
        } catch (const std::exception&) {
            threw = true;
        }
        check(threw, "missing argument raises");
    }

    // 类型错误必须抛（字符串喂给 int 参数）。
    {
        bool threw = false;
        try {
            (void)Corona::Script::Python::call_dynamic("sum", nb::make_tuple(nb::str("5")));
        } catch (const std::exception&) {
            threw = true;
        }
        check(threw, "type mismatch raises");
    }

    if (g_failures == 0) {
        std::printf("PythonDynamicBindingTests: all checks passed\n");
    }
    // 不调用 Py_Finalize：nanobind 对象在解释器收尾阶段的析构顺序没有保证。
    return g_failures == 0 ? 0 : 1;
}
