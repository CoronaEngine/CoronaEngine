#pragma once

#include <services/reflection/reflection.h>

namespace Corona::Systems::UI {

/// 编辑器模块持有返回的注册凭据，生命周期独立于页面导航。
[[nodiscard]] Reflection::RegistrationResult register_editor_ui_functions(Reflection::Registry& registry);

/// 安装动态事件 sink：页面里由 `window.__coronaEmit(name, payload)` 接收。
/// sink 在调用线程同步执行，实际的 JS 执行会投递到浏览器 UI 线程。
void install_dynamic_event_sink();

/// 在 renderer 线程立即同步一次注册表（调试与测试用）。
void refresh_dynamic_functions_now();

}  // namespace Corona::Systems::UI
