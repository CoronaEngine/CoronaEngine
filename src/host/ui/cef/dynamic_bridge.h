#pragma once

// UI 侧动态绑定入口：运行时值容器与注册表在 services/dynamic_binding/dynamic_binding.h，
// 这里保留 UI 的历史名字，并额外提供 renderer 线程上的同步入口。

#include "services/dynamic_binding/dynamic_binding.h"

namespace Corona::Systems::UI {

using namespace Corona::DynamicBinding;

/// 向所有已创建的页面推送一个事件：页面里由 `window.__coronaEmit(name, payload)` 接收。
/// 任意线程可调用；实际的 JS 执行会投递到浏览器 UI 线程。
void publish_dynamic_event(const std::string& name, const std::string& json_payload);

/// 在 renderer 线程立即同步一次注册表（调试与测试用）。
void refresh_dynamic_functions_now();

}  // namespace Corona::Systems::UI
