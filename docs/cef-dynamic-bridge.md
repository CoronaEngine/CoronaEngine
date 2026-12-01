# CEF 动态接口注入

把 C++ 能力暴露给页面，不需要为每个函数手写 V8 绑定：在运行时描述"函数名 + 参数规则 + 回调"，
CEF 层在页面上下文创建时把它们挂成 `window.coronaNative.<name>`，也可以在页面运行期间增删。

## 架构

```
宿主 / 插件                       任意线程
   │ register_dynamic_function(DynamicFuncDesc)
   ▼
DynamicFunctionRegistry           全局注册表（互斥锁）
   │
   ▼                                    renderer 线程
DynamicV8Handler                 按 ParamSpec 运行时校验 + 补默认值 + 调回调
   │
   ▼
window.coronaNative.<name>        页面可见
```

CEF 侧只有一个通用 handler（`src/systems/ui/cef/dynamic_bridge.cpp`），不随接口数量增长。

## 用法

```cpp
#include <corona/systems/ui/dynamic_bridge.h>

using namespace Corona::Systems::UI;

DynamicFuncDesc desc;
desc.name = "log";
desc.params = {
    {"message", ValType::String, false, {}},            // 必填
    {"level",   ValType::Int,    true,  std::int64_t{1}}, // 可选，默认 1
};
desc.is_variadic = false;
desc.callback = [](const DynamicArgs& args) -> DynamicValue {
    // args 已按 params 校验并补齐默认值
    return true;
};
register_dynamic_function(std::move(desc));
```

页面里：

```js
window.coronaNative.log("hello");          // level 缺省为 1
window.coronaNative.log("hello", 3);
window.coronaNative.__functions();          // "log,ping" —— 当前注入列表
```

## 运行时控制注入

- **数量**：注册表有多少条，页面上就有多少个函数；注册/注销随时进行。
- **参数规则**：`ParamSpec` 在运行时决定（类型、可选、默认值、是否变长），不涉及模板。
- **热注入**：页面已加载后修改注册表，调用 `refresh_dynamic_functions()` 同步到所有上下文；
  新增函数挂上、注销函数摘掉。内部投递到 renderer 线程执行，任意线程可调用。

## 值映射

| `DynamicValue` | JS |
|---|---|
| `std::monostate` | `undefined` |
| `bool` | `boolean` |
| `std::int64_t` | `number`（超出 int32 用 double） |
| `double` | `number` |
| `std::string` | `string` |

对象/数组请用 JSON 字符串承载（CEF 层不引入 JSON 库）。返回值同样按此表转换。

## 线程模型

本工程的 CEF 是**单进程 + 主线程消息循环**（`cef_app.cpp` 的 `single-process` 开关 +
`multi_threaded_message_loop = false`），消息循环由 `UiSystem::update()` 驱动，因此：

- `OnContextCreated` 与函数回调都跑在**引擎主线程**；
- 回调里可以直接调引擎/SDK（写接口入队，读接口不阻塞）；
- 不要从回调里做长阻塞操作（会拖住整帧）。

如果将来改成多进程 CEF，这一层需要换成消息路由（`CefMessageRouter`），但注册表与
`ParamSpec` 校验逻辑可以原样复用。

## 自测

`DynamicValueTests` 覆盖参数校验、默认值补全、类型不匹配、变长参数、`Any` 与注册表语义
（不依赖 CEF）。`CefAppTests` 断言 app 现在会安装 render-process handler。
