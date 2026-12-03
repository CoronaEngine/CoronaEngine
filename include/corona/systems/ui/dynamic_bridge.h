#pragma once

// 核心在 <corona/dynamic_binding.h>；这里保留 UI 侧的历史名字，供 CEF 桥与既有代码使用。

#include <corona/dynamic_binding.h>

namespace Corona::Systems::UI {

using namespace Corona::DynamicBinding;

/// 向所有已创建的页面推送一个事件：页面里由 `window.__coronaEmit(name, payload)` 接收。
/// 任意线程可调用；实际的 JS 执行会投递到浏览器 UI 线程。
void publish_dynamic_event(const std::string& name, const std::string& json_payload);

}  // namespace Corona::Systems::UI
