# 引擎源码导航

对外发布的 C 接口统一声明在 [CoronaEngineC.h](../include/CoronaEngineC.h)。`src/abi` 和 `src/reflection` 都是引擎内部目录。

## ABI

| 目录 | 职责 |
|---|---|
| [abi/engine](abi/engine) | 实现 `get_engine_api` 和引擎 C 函数表，调用 `sdk/` 中的 C++ 实现 |
| [abi/reflection](abi/reflection) | 将反射注册表导出为 C 函数表，管理快照、调用结果和元数据的生命周期 |
| [abi/services](abi/services) | 宿主与仓库内插件共享的 C 服务协议，包括应用、显示和脚本服务 |
| [abi/bindings](abi/bindings) | 供调用方复用的 C++ 适配代码，包括数据转换、参数绑定和脚本上下文 |

## 反射

| 目录 | 职责 |
|---|---|
| [reflection/core](reflection/core) | 类型、注册表、对象引用、参数转换和调用 |
| [reflection/scene](reflection/scene) | 声明场景 SDK 的类型、属性、方法和全局函数 |
| [reflection/host](reflection/host) | 注册输入及日志接口，通过 [JSON 绑定](reflection/host/json_binding.h) 处理反射请求，控制编辑器页面能访问的能力 |

新增场景能力时，先在 `sdk/` 实现行为，再在 [scene/registration.cpp](reflection/scene/registration.cpp) 中注册。通用 JSON 绑定读取全部 API 可见声明。[编辑器宿主](reflection/host/editor_reflection.cpp) 选择 `editor` 元数据作为页面访问策略。注册全局函数或对象类型时用 `.meta("editor", true)` 开放给编辑器，对象成员默认继承，可用 `.meta("editor", false)` 排除。Python 的解释器和对象生成逻辑留在 [Python 插件](../plugins/python/src/python)，浏览器通信留在 [CEF 插件](../plugins/cef)。

新增插件服务时，在 `abi/services/` 描述 C 函数表，在 `host/` 或具体插件内实现服务。跨动态库传递的数据遵循 C ABI 的所有权约定。
