# `embedded_python/host` 边界

`host` 是嵌入式 Python 的宿主层：启动、生命周期、帧循环、原生边界。它不持有场景、不解析
存档、不做业务编排。

| 文件 | 职责 |
|---|---|
| `bootstrap.py` | 一次性初始化（`sys.path`、日志、关停钩子）与两个入口 `run` / `loop` |
| `lifecycle.py` | `CoronaEditor` 状态机、`faulthandler` 看门狗、单帧 `update_runtime` |
| `loop.py` | 帧循环：轮询 `should_stop`、60 Hz tick、空闲睡眠、退出时 shutdown |
| `native.py` | 唯一的 C++ 边界：模块加载、`dynamic_call`、`dynamic_functions`、`should_stop` |
| `logging.py` | 日志级别映射、`send_log` handler、stdout/stderr 接管 |
| `mcp.py` | 可选：按 `CORONA_MCP` 在 daemon 线程里起 FastMCP 服务；工具只经 `bridge.py` |

## 规则

- **两个入口，不多不少**：C++ 只按名字解析 `main.run` 与 `main.loop`；宿主不得要求 C++ 再
  解析第三个名字。需要新的调用方向时，先设计传输层，别在宿主里加钩子。
- **import 无副作用**：`import main` 不得启动运行时、不得写盘、不得失败；缺少原生模块时
  `native.load()` 返回 `None`，在真正调用处才抛 `NATIVE_UNAVAILABLE`。
- **缺绑定必须可诊断**：`should_stop` 缺失时记一次 `event=host.binding.unavailable` 并抛出；
  不允许"每帧异常"或"静默空转"。
- **不吞异常**：循环只在 `finally` 里做 shutdown；`update_runtime` 抛出的异常照常上抛。
- **不持场景**：宿主不 import `bridge/`，也不缓存场景值。`mcp.py` 只做启动，导入的是
  `mcp_server/`，工具层自己去调 `bridge.py`。
- **MCP 是可选旁路**：默认不启动；`CORONA_MCP` 打开才起一个 daemon 线程，默认在
  `127.0.0.1:8765` 上服务 HTTP（编辑器没有干净的 stdio 协议流：`sys.stdout` 被日志接管，
  C++ 日志也占控制台）。启动失败（缺 `fastmcp`、工具模块异常、端口非法）只记
  `event=mcp.*`，不阻断 `run()`。工具里不能 `print()`。
- **不定义传输**：请求队列、JSON 信封、超时属于下一轮的 C++ 传输层；`loop.py` 里只有接入点
  注释，没有协议代码。

## 关停

`stop_requested → stopping → stopped`；`shutdown_runtime` 幂等并复用同一快照。循环的正常退出
与 `atexit` 钩子共享这一条路径，解释器不做 `Py_Finalize`。
