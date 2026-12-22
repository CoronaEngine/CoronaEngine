#pragma once

// Python 侧的运行时动态绑定：与 CEF 同一套注册表（通过宿主 C ABI 访问），Python 模块里
// 提供 dynamic_call / dynamic_functions，并从脚本可见的类型和函数描述生成 Python 绑定。

#include <nanobind/nanobind.h>
#include <CoronaEngineC.h>

namespace Corona::Script::Python {

nanobind::object read_signal_value(const reflection_value& value);
void settle_signal(const plugin_host_api& host, void* token, uint64_t id, bool ok, nanobind::handle result);

/// 在模块初始化时调用一次：注册 dynamic_call / dynamic_functions 并同步当前注册表。
void install_dynamic_bindings(nanobind::module_& module);

/// 刷新命名空间、签名和类型，保留仍有效的类身份并移除已注销的导出。
void refresh_dynamic_bindings();

/// 直接派发一次调用（解释器必须在运行中）。模块的 dynamic_call 也走这里。
nanobind::object call_dynamic(const std::string& name, nanobind::tuple arguments);

}  // namespace Corona::Script::Python
