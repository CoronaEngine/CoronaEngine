# API Ownership

跨层契约按调用方分裂，Python 侧只有**两组**，互不重叠：

| 语义 | C++ owner | Python 侧 | 调用方 |
|---|---|---|---|
| 宿主支持 | [`host_support_bindings.cpp`](../src/host/script/python/host_support_bindings.cpp) 的 `send_log`、`python_runtime_phase`、`should_stop` | `host/native.py`、`host/logging.py`、`host/lifecycle.py` | 宿主自身 |
| 场景接口 | [`scene_bridge.cpp`](../src/host/scene_bridge/scene_bridge.cpp) 注册的 `scene.*` / `actor.*` / `camera.*` / `model.*` | `bridge.py`（错误码出口）+ `CoronaEngine` 运行期命名空间（C++ 生成） | 编辑器脚本、MCP 工具与测试 |
| 编辑器信号 | [`editor_bridge.cpp`](../src/host/editor_bridge/editor_bridge.cpp) 注册的 `editor.signal` / `editor.results` | `signals.py`（语义）+ `CoronaEngine` 运行期命名空间 | 编辑器页面与编辑器脚本 |
| 存档 | 无（纯 Python） | `archive/` | 直接调用 `archive.*` 的代码 |

宿主支持中的编辑器信号邮箱、输入队列/输入模式和窗口显示请求由
[`corona::host_services`](../src/services/host_services) 拥有；UI 模块写入输入队列，CEF/UI
通过 C++ 直接使用服务，Python 插件则经 `cp_host_api` 访问同一组服务。没有 UI 时窗口显示请求
为空操作。场景桥与编辑器桥只依赖这个服务层和核心，不依赖 UI、CEF 或编辑器前端。

`dynamic_call` / `dynamic_functions` 由 [`dynamic_bindings.cpp`](../src/host/script/python/dynamic_bindings.cpp)
绑定。Python 是外部插件：该文件通过宿主 `cp_host_api` 的 `visit_dynamic_functions` /
`dynamic_call` 访问进程级 `DynamicFunctionRegistry`——与 CEF 动态桥同一张表，不直接包含
`services/dynamic_binding` 的 C++ 头，也不链接引擎目标。`dynamic_bindings.cpp` 还按名字里的 `.`
生成 `CoronaEngine.scene/actor/camera/model/engine` 命名空间，所以新增一个场景函数不需要任何
Python 改动。

`mcp_server/` 不是第三组 API：它只经 `bridge.py` 调动态函数，不直接 import `host/native.py`，
因此场景接口的 owner 仍然只有一个。

## 规则

1. **一份 schema**：Python 侧只传名字和参数；场景函数的参数形状由 `src/host/scene_bridge` 拥有，
   编辑器信号的形状由 `src/host/editor_bridge` 拥有。禁止在 Python 里定义第二套 desc/transform 校验。
2. **只调已注册的名字**：`mcp_server/` 里的每个 `call("...")` 都必须能在 `src/host/scene_bridge`
   或 `src/host/editor_bridge` 里找到；`CoronaEngine` 命名空间本身就是从注册表生成的。守卫测试
   `tests/tools/test_python_native_surface.py` 会比对两张表。
3. **错误只有一个出口**：`bridge.py` 把缺绑定翻成 `NATIVE_UNAVAILABLE`、把原生异常翻成
   `SERVICE_FAILED`；`BridgeError` 原样上抛。码表在
   [`tests/tools/rejection_codes.py`](../tests/tools/rejection_codes.py)。
4. **archive 不依赖原生模块**：它不 import `host/`，也不 import `bridge.py`；解析失败抛
   `ArchiveParseError`（自带 code），数据级问题进 `diagnostics`。
5. **不把场景事实搬进 Python**：缓存只能是任务状态。读值永远来自 `dynamic_call`。
6. **不重新引入已删的面**：`CoronaEngine.script` 对象模型、Web dispatcher、服务队列、
   服务白名单、JSON 信封都不再存在；要重启其中任何一个，需要明确的设计与调用方。

## 历史

`backend`、`CoronaCore`、`CoronaPlugin`、`utils`、`scripts`、`script_runtime/`、`api/`、
`plugins/`、`runtime/registry.py`、`runtime/editor_host.py` 的 `WebBridgeService` 与
dispatcher，以及 JSON manifest 均已删除，不提供兼容层。
