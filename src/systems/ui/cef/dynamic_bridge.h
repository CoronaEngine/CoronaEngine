#pragma once

// 内部辅助：热注入的同步入口。公共 API 在 <corona/systems/ui/dynamic_bridge.h>。

namespace Corona::Systems::UI {

/// 在 renderer 线程立即同步一次注册表（调试与测试用）。
void refresh_dynamic_functions_now();

}  // namespace Corona::Systems::UI
