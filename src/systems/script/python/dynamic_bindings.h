#pragma once

// Python 侧的运行时动态绑定：与 CEF 同一套注册表（services/dynamic_binding/dynamic_binding.h），Python 模块里
// 提供 dynamic_call / dynamic_functions，并把合法标识符形式的函数挂成模块属性。

#include <nanobind/nanobind.h>

namespace Corona::Script::Python {

/// 在模块初始化时调用一次：注册 dynamic_call / dynamic_functions 并同步当前注册表。
void install_dynamic_bindings(nanobind::module_& module);

/// 把注册表中新增/变化的名字挂成模块属性（页面热注入的 Python 对应物）。
void refresh_dynamic_bindings();

/// 直接派发一次调用（解释器必须在运行中）。模块的 dynamic_call 也走这里。
nanobind::object call_dynamic(const std::string& name, nanobind::tuple arguments);

}  // namespace Corona::Script::Python
