#pragma once

// UI 侧动态绑定入口：运行时值容器与注册表在 services/dynamic_binding/dynamic_binding.h，
// 这里保留 UI 的历史名字，并额外提供 renderer 线程上的同步入口。

#include <services/dynamic_binding/dynamic_binding.h>

namespace Corona::Systems::UI {

/// 安装动态事件 sink：页面里由 `window.__coronaEmit(name, payload)` 接收。
/// sink 在调用线程同步执行，实际的 JS 执行会投递到浏览器 UI 线程。
void install_dynamic_event_sink();

/// 在 renderer 线程立即同步一次注册表（调试与测试用）。
void refresh_dynamic_functions_now();

}  // namespace Corona::Systems::UI
