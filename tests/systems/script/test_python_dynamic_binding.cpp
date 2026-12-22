// 端到端：注册函数 → 启动解释器 → 经 nanobind 派发调用，校验转换与错误路径。
//
// 这里不 import 模块：模块入口编译在 UI 目标里、运行需要 CEF 运行时。派发逻辑与模块的
// dynamic_call 是同一个函数，所以覆盖到的是真实路径。

#include <host/host_dynamic.h>
#include "dynamic_bindings.h"
#include <host/plugin_host/plugin_host.h>
#include <host/script/plugin_runtime.h>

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
    using namespace Corona::Reflection;

    Corona::Host::PluginContext plugin_context("dynamic-test");
    plugin_environment environment{};
    environment.header.size = sizeof(environment);
    environment.header.version = ABI_VERSION;
    environment.config_json = "{}";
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
    auto ping = Corona::Host::register_host_dynamic_functions(registry);
    check(ping.ok(), "register host ping");
    Registration batch;
    batch.function("sum", +[](std::int64_t a, std::int64_t b) { return a + b; })
        .param("a").param("b", std::int64_t{10}).expose_to_scripts();
    batch.function("echo_unsigned", +[](std::uint64_t n) { return n; })
        .param("n").expose_to_scripts();
    auto functions = registry.commit(std::move(batch));
    check(functions.ok(), "register sum");

    Py_Initialize();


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

    {
        auto result = Corona::Script::Python::call_dynamic(
            "sum", nb::make_tuple(nb::int_(5), nb::none()));
        check(nb::cast<std::int64_t>(result) == 15, "Python None keeps the default");
    }

    {
        auto result = Corona::Script::Python::call_dynamic(
            "echo_unsigned", nb::make_tuple(nb::int_(UINT64_MAX)));
        check(nb::cast<std::uint64_t>(result) == UINT64_MAX, "full unsigned integer round trip");
    }
    {
        auto result = Corona::Script::Python::call_dynamic(
            "ping", nb::make_tuple(nb::str("a\0b", 3)));
        check(nb::cast<std::string>(result) == std::string("pong: a\0b", 9), "embedded NUL round trip");
    }

    if (g_failures == 0) {
        std::printf("PythonDynamicBindingTests: all checks passed\n");
    }
    // 不调用 Py_Finalize：nanobind 对象在解释器收尾阶段的析构顺序没有保证。
    return g_failures == 0 ? 0 : 1;
}
