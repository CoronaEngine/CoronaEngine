#pragma once

// 把场景 SDK 与编辑器宿主能力注册成 CEF 动态接口（见 docs/cef-dynamic-bridge.md）。
//
// 调用时机：UI 系统初始化并创建页面之前调用一次即可；重复调用无害。函数挂在
// `window.coronaNative` 下，命名空间与方法名见文档。
// This facade installs two independent modules: EngineBridge (engine-facing bridge) and
// EditorBridge (editor mailbox and editor-only host methods).

namespace Corona::Host::Bridge {

/// 注册引擎宿主桥和编辑器宿主桥的全部动态函数。
void install();

/// 注销两个宿主桥注册的全部函数（测试与热重载用）。
void uninstall();

}  // namespace Corona::Host::Bridge
