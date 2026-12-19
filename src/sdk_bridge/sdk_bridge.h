#pragma once

// 把场景 SDK 注册成 CEF 动态接口（见 docs/cef-dynamic-bridge.md）。
//
// 调用时机：UI 系统初始化并创建页面之前调用一次即可；重复调用无害。函数挂在
// `window.coronaNative` 下，命名空间与方法名见文档。
// This is editor/host integration, not part of the engine SDK.

namespace Corona::Host::Bridge {

/// 注册 scene / actor / camera / model 组函数。
void install();

/// 注销本模块注册的全部函数（测试与热重载用）。
void uninstall();

}  // namespace Corona::Host::Bridge
