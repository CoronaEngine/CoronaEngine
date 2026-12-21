# Corona Engine — Embedded Python runtime

`embedded_python` 是嵌入引擎进程的 Python 运行时。它只做三件事：

1. **宿主**：给 C++ 两个入口（`main.run` / `main.loop`），跑生命周期与看门狗；
2. **场景读写**：把进程级动态函数表（`scene.*` / `actor.*` / `camera.*` / `model.*`）包成
   Python 函数，供脚本与测试调用；
3. **存档库**：`project.json` 工程、JSON 场景与外部场景（Mitsuba / PBRT）的解析、校验、原子写盘。

它**不再**是编辑器后端：没有 Web 服务、没有 JSON 信封、没有服务注册表。

## 入口

```python
import main

main.run()    # 初始化运行时，立即返回
main.loop()   # 在自己的线程上进入帧循环，直到宿主请求停止
```

C++ 只按名字解析这两个入口，别处不再有 C++ → Python 的调用（见
[python_api.cpp](../src/host/script/python/python_api.cpp)）。

## 目录

| 路径 | 职责 |
|---|---|
| `main.py`、`host/bootstrap.py` | 两个入口与一次性初始化 |
| `host/lifecycle.py`、`host/loop.py` | 状态机、看门狗、帧循环 |
| `host/native.py` | 唯一的 C++ 边界：模块加载、`dynamic_call`、`should_stop` |
| `host/logging.py` | 把 Python 日志写进引擎日志（`send_log`） |
| `bridge.py` | 唯一的动态调用出口：`call` / `available`，把原生异常翻成 `BridgeError` |
| `CoronaEngine`（原生模块） | 运行期把注册表映射成 `scene/actor/camera/model/engine` 命名空间，编辑器脚本直接 `import` |
| `mcp_server/` | 可选：FastMCP 工具层，经 `bridge.call` 调注册表 |
| `archive/` | 纯数据层：解析、校验、写盘、外部场景导入 |
| `tests/` | 约 78 个用例（archive + bridge + host + mcp），其中 2 个需要外部资产、默认 skip |

## 边界

- **Python 不推进帧**：`tick()` / `pump_ui()` 都由宿主线程调用；Python 的写入入队，由 DAG 边界
  落地，Python 只读已发布快照。
- **只有一份 schema**：`bridge.py` 只按名字调已注册的动态函数，不复制参数形状；桥那一侧
  （`src/host/scene_bridge`）是唯一 owner。编辑器脚本用的 `CoronaEngine.scene.*` 同样由注册表生成。
- **端到端验证**：`CoronaEngine` 命名空间与 C++ 动态函数表除了静态名字守卫，还有
  [tests/sdk/test_python_sdk_smoke.cpp](../tests/sdk/test_python_sdk_smoke.cpp) 跑真实引擎 +
  嵌入式 CPython，用 `CoronaEngine.scene.create(...)` 建场景/建 Actor 并回读。
- **archive 不依赖原生模块**：`archive/` 不 import `host/` 或 `bridge.py`，可单独测试。

## MCP（可选）

设置 `CORONA_MCP=1`（或 `true` / `yes` / `on`）后，`host/bootstrap.py` 的 `run()` 会在启动运行时
之后，在名为 `corona-mcp` 的 daemon 线程里起一个 FastMCP 服务。工具经 `bridge.call` 调注册表：
`engine_info`、`scene_*`、`actor_*`、`camera_*`、`model_import`，共 20 个（清单见
[mcp_server/tools.py](mcp_server/tools.py)）。

- 默认**HTTP**传输：`http://127.0.0.1:8765/mcp`（`CORONA_MCP_HOST` / `CORONA_MCP_PORT` 可改）。
  编辑器里不用 stdio：宿主把 `sys.stdout` 接管到了日志，C++ 日志也占着控制台，没有干净的协议流；
  `CORONA_MCP_TRANSPORT=stdio` 只留给自己拥有进程 stdio 的测试宿主。
- 启动失败（没装 `fastmcp`、工具模块出错、端口非法）只记 `event=mcp.start_failed` /
  `event=mcp.port_*`，不影响编辑器启动。
- 工具线程与宿主循环并发：写操作仍由引擎在下一帧落地，读的是已发布快照；Python 侧由 GIL 串行。
- 工具里不得 `print()`；日志走引擎日志，不写协议通道。
- 依赖：`fastmcp` 已列入 [runtime-requirements.txt](runtime-requirements.txt)，随引擎 Python
  运行时部署；不启用 MCP 的宿主也会带上这份依赖（约 39 MB）。

## 文档

- [ARCHITECTURE.md](ARCHITECTURE.md)：层次、依赖方向、生命周期。
- [API_OWNERSHIP.md](API_OWNERSHIP.md)：两个 Python 面的 owner 与规则。
- [config/BOUNDARY.md](config/BOUNDARY.md)：路径与运行时配置边界。
- [host/BOUNDARY.md](host/BOUNDARY.md)：宿主机制与原生边界。
- [../docs/interface-contract.md](../docs/interface-contract.md)：跨层契约快照。

## 历史

`api/`、`backend/`、`CoronaCore`、`CoronaPlugin`、`utils/`、`scripts/`、`script_runtime/`、
`plugins/` 与 `runtime/` 已删除；Web → Python 的桥（dispatcher、服务队列、`WebBridgeService`）
随 Web 面一起删除，不提供兼容层。新增代码不得重新引入这些路径或名字。
