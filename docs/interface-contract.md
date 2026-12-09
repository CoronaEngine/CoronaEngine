# 接口契约（C++ / Python）

这份文档是跨层接口的**手工快照**。名字的权威来源永远是绑定源码；本文只记录当前有哪些面、
谁拥有形状、失败怎么表达。

## 现状

编辑器 Web 面（`CoronaEditor` 前端、`src/systems/ui/cef` 的 V8 绑定、`src/systems/ui/editor_api`）
已删除；新的前端还没落地，因此**当前没有 Web → C++ 的契约**，也没有 Web → Python 的桥。
今天存在的只有两条：

| 边界 | 方向 | 形状 |
|---|---|---|
| C++ → Python | 宿主持有 | 两个具名入口 `main.run` / `main.loop` |
| Python → C++ | Python 调用 | 7 个原生名 + 进程级动态函数表（按 `.` 生成命名空间） |

## C++ → Python

C++ 只按名字解析两个入口（[python_api.cpp](../src/systems/script/python/python_api.cpp)）：

| 名字 | 时机 | 语义 |
|---|---|---|
| `main.run` | 解释器就绪后一次 | 初始化运行时，立即返回 |
| `main.loop` | script 线程一次 | 进入帧循环，直到宿主请求停止；返回值是关停快照 |

不探测其它钩子，不 `hasattr`，不加第三个名字。

## Python → C++

| 面 | 名字 | 声明处 | 用途 |
|---|---|---|---|
| 宿主支持 | `send_log` | [host_support_bindings.cpp](../src/systems/script/python/host_support_bindings.cpp) | Python 日志写进引擎日志 |
| | `python_runtime_phase` | 同上 | 更新原生侧诊断相位 |
| | `should_stop` | 同上 | 宿主是否请求停止；无协调器时 `False` |
| | `signal_take` | 同上 | 取一条编辑器信号 `(id, name, payload)`；无信号时 `None` |
| | `signal_settle` | 同上 | 交回一条信号的结果 `(id, ok, json)`；C++ 不解释内容 |
| 动态接口 | `dynamic_call` | [dynamic_bindings.cpp](../src/systems/script/python/dynamic_bindings.cpp) | 按名字调用注册表中的函数 |
| | `dynamic_functions` | 同上 | 当前注册的全部名字 |
| | `CoronaEngine.<group>.<method>` | 同上（运行期按注册名生成） | 命名空间：`scene` / `actor` / `camera` / `model` / `engine`，编辑器脚本直接调用 |

`dynamic_call` 读的是进程级 `DynamicFunctionRegistry`——与 CEF 动态桥同一张表。SDK 桥
（[sdk_bridge.cpp](../src/sdk_bridge/sdk_bridge.cpp)）把 `Corona::Sdk` 注册进去：

| 组 | 名字 |
|---|---|
| `engine` | `info`、`exit` |
| `scene` | `list`、`create`、`destroy`、`info`、`set_name`、`set_enabled`、`set_simulation_enabled`、`assets`、`environment`、`set_environment` |
| `actor` | `list`、`create`、`destroy`、`info`、`transform`、`set_transform`、`set_visible`、`set_name`、`set_materials`、`bounds`、`asset_state` |
| `camera` | `list`、`create`、`destroy`、`info`、`set_pose`、`set_view`、`set_projection`、`set_active` |
| `model` | `import`、`state`、`release` |

命名空间由 `refresh_dynamic_bindings()` 在模块初始化时按注册名生成：带点的名字按 `.` 拆开，
组是 `types.SimpleNamespace`（只能属性访问，不是子模块），没有点的名字直接挂成模块属性。
命名空间在首次 `import CoronaEngine` 时定型；运行期新增的组需要重跑 `refresh_dynamic_bindings()`
（C++ 侧目前没有调用点），`dynamic_call` 不受影响。

## 编辑器信号（Web → Python）

页面不直接改场景：它发一个**名字**，`embedded_python` 决定这个名字做什么。

| 方向 | 入口 | 形状 |
|---|---|---|
| Web → C++ | `coronaNative['editor.signal'](name, payloadJson)` | 入队并返回 id；0 表示队列满 |
| Web → C++ | `coronaNative['editor.results']()` | 取走已结算的结果 `[{id, ok, json}]` |
| C++ → Python | `signal_take` / `signal_settle` | 见上表 |

名字对 C++ 是不透明字符串；分发只在 `embedded_python/signals.py`，未注册的名字由运行时回
`INVALID_ARGUMENT`。当前注册了工程类 `project.create` / `open` / `current` / `recent` / `save` /
`import` / `close`，以及蓝图类 `blueprint.list` / `get` / `save` / `delete`。C++ 侧只有一张 64 条
的信箱和三个函数，新增编辑器功能不需要再动 C++。

蓝图方向没有新增动态函数：页面只发**节点图**，Python 侧 `blueprint_codegen` 生成源码，校验后写
`<project>/blueprints/<id>.json` 与 `<id>.py`（`.py` 自带 `__line_map__`，运行时按它回溯节点）。
生成器与运行时同仓库，蓝图侧不需要知道 `ctx` 接口。

| 名字 | 请求 payload | 结果 |
|---|---|---|
| `blueprint.list` | `{scene}` | `{scene_id, documents:[{id,name,updated_at}]}` |
| `blueprint.get` | `{scene, id}` | `{id,name,updated_at,graph,variables,source,source_stale}` |
| `blueprint.render` | `{scene, id?, name, graph, variables}` | `{source, line_map, diagnostics, ok, handler_count}`（不写盘） |
| `blueprint.save` | `{scene, id, name, graph, variables}` | `{id,updated_at,source_stale}` |
| `blueprint.delete` | `{scene, id}` | `{deleted}` |

## 值形状

- 句柄是桥分配的小整数（`scene` / `actor` / `camera` / `model` id）；销毁后不再有效。
- `vec3` / 颜色是定长数组；`rotation` 是 `{pitch, yaw, roll}`（弧度，X→Y→Z）。
- 键名一律 snake_case；desc 的所有字段可选，缺省继承 SDK 默认值。
- 写入入队，在下一次 `Engine::tick()` 落地；读返回已提交值。

## 失败

失败分两种调用方式：

- **直接调命名空间**（`CoronaEngine.scene.*`，编辑器脚本的默认方式）：抛原生异常。参数/名字
  不合法 → `ValueError`；SDK 状态失败（如 `create_actor: NotReady`）→ `RuntimeError`。
- **经 `bridge.py`**（需要错误码的 Python 代码、MCP 工具）：统一抛 `BridgeError(code, message)`。

`BridgeError` 的码表：

| 情形 | code |
|---|---|
| 原生模块缺失、缺 `dynamic_call`、缺 `should_stop` | `NATIVE_UNAVAILABLE` |
| 原生调用抛错（未知函数、参数不合法、SDK 状态失败） | `SERVICE_FAILED` |
| 请求形状不合法（缺键、未知键、非法值） | `INVALID_ARGUMENT` |
| 项目路径不可用 | `INVALID_PROJECT_PATH` |
| 写盘失败 | `SAVE_FAILED` / `FILE_OPERATION_FAILED` |

码表在 [rejection_codes.py](../tests/tools/rejection_codes.py)；调用方只认 `code`，不解析
`message`。存档解析的**数据级**问题不走异常：`ArchiveParseError` 自带 code，
`diagnostics` 由调用方决策。

## 稳定码（调用方可以分支的）

以下沿用既有词表。本仓库当前**没有 Web 面**，这些码今天没有发射方；它们是为重建的前端
保留的契约，重建时按这张表分支，不要按 `message` 分支。

| code | 调用方应当做什么 |
|---|---|
| `PERMISSION_DENIED` | 这个调用方不能做；禁用入口 |
| `CONTEXT_CHANGED` | 页面上下文被替换；整次调用重试 |
| `INVALID_ARGUMENT` | 请求不合法；修请求，不要重试 |
| `NATIVE_UNAVAILABLE` | 原生线程没接单；稍后重试 |
| `WINDOW_CLOSED` | 窗口已消失；停止寻址 |
| `CREATE_FAILED` | 原生宿主没造出窗口；上报 |
| `PROJECT_CONTEXT_CHANGED` | 场景/存档已被换掉；重新加载 |
| `READ_ONLY` | 场景只读；不要写 |
| `READ_ONLY_PROJECT` | 项目只读；不要写 |
| `CONFLICT` | 另一个写者先到；重载后重试 |
| `ACTOR_VERSION_CONFLICT` | Actor 已前进；重载后重试一次 |
| `CAMERA_NOT_FOUND` | 目标相机不存在；刷新 |
| `ACTOR_NOT_FOUND` | 目标 Actor 不存在；刷新 |
| `RESOURCE_NOT_FOUND` | 资源不存在；重新选择 |
| `FILE_NOT_FOUND` | 文件不存在；刷新 |
| `DOCUMENT_CONFLICT` | 文档比较交换失败；重读再提交 |
| `EDITOR_API_TIMEOUT` | 传输层超时；可重试 |
| `SERVICE_BUSY` | 服务在忙；稍后重试 |
| `SERVICE_UNAVAILABLE` | 服务没起来；稍后重试 |
| `SERVICE_FAILED` | 服务返回失败；看日志 |

## 已删除

- 8 个命名空间 / 54 个方法的 Web 面（`window.corona.*`）与其 `editor_operation_table.h`。
- `corona.bridge.call`、JSON 信封、服务白名单、`WebBridgeService` 与 dispatcher 注册。
  **现在的编辑器信号不是它**：C++ 不持有名字、没有服务白名单、没有 dispatcher；名字只活在 Python 侧的表里。
- `project_archive` / `project_files` 两个 Python 服务及其 11 个函数。

新前端应当直接建在场景 SDK 与动态函数表上，不要再造一条按名字分发的桥。




