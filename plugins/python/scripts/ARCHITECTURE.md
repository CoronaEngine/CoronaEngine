# Editor Architecture

## 三层职责

| 层 | 负责 | 不负责 |
|---|---|---|
| C++ | 场景/Actor/资源的当前内存值、渲染、帧边界 | 存档格式、文档读写 |
| 场景 SDK 反射（`src/sdk/reflection`） | 声明 SDK 对象、属性、方法和调用参数 | 业务编排 |
| Python | 宿主入口、生命周期、动态函数封装、存档解析/校验/写盘 | 场景事实、帧推进、渲染 |

Python 不持有场景：它调用的每个读操作都回到 C++，每个写操作都入队等宿主线程落地。

## 两个 Python 面

| 面 | 谁装 | 谁调 |
|---|---|---|
| 宿主支持：`send_log`、`python_runtime_phase`、`should_stop` | `host_support_bindings.cpp` | `host/logging.py`、`host/lifecycle.py`、`host/native.py` |
| 场景接口 | `reflection_bindings.py` 生成 `CoronaEngine` 命名空间与反射对象 | 编辑器、蓝图、MCP |

## 目录与依赖方向

```
main.py → host/bootstrap.py → host/lifecycle.py, host/loop.py, host/native.py
game/runtime.py → blueprint/runtime.py, shared/project_service.py
editor/play_session.py → game/runtime.py
blueprint/service.py → blueprint/codegen.py, editor/transactions.py
ui/service.py → ui/codegen.py, editor/transactions.py
host/mcp.py → mcp_server/server.py → mcp_server/tools.py → shared/interface_registry.py
blueprint/codegen.py → blueprint/catalog.py → shared/interface_registry.py
```

MCP 和蓝图通过 `host/native.py` 加载 SDK，将其传给共享注册表。
MCP 仅在启用时加载 FastMCP。蓝图和播放器不依赖 MCP 服务。
详见 [接口注册与使用范围](API_OWNERSHIP.md)。

## 生命周期

```
created → initializing → initialized → running → stop_requested → stopping → stopped
```

- 初始化幂等；关闭是终态，之后再 `start/initialize` 返回 `False`。
- `main.loop()` 轮询 `should_stop()`，60 Hz 调 `update_runtime()`（相位上报 + 看门狗），
  空闲睡 4 ms；退出时 `finally` 走同一条 `shutdown_runtime()`。
- 看门狗用 `faulthandler`，2 秒无进展把线程栈写进
  `<exe>/logs/python_faulthandler.log`；只在工作区启用，不覆盖帧间睡眠。
- 解释器不做 `Py_Finalize`：清理必须发生在 `shutdown_runtime` 内。

## 线程与事实

- 默认只有 script 线程在 Python 里跑（C++ 保证）。启用 MCP 时 `host/mcp.py` 额外起一个
  `corona-mcp` daemon 线程跑 FastMCP；两个线程都通过 `CoronaEngine` 调反射接口，
  Python 侧由 GIL 串行。
- 写操作返回后要等宿主线程下一次 `tick()` 才落地；`engine.create_scene` 返回的 id 立即可用，
  但读到的是上一次提交值。
- Python 里的任何缓存都只是任务状态，不是场景事实。

## 不做的事

- 不定义 Web → Python 的传输：前端 JSON 契约与队列绑定属于下一轮，由 C++ 侧决定。
- 不在 Python 里推进帧。
- 不提供第二份接口描述：函数名与参数形状的 owner 是 `src/sdk_bridge` 与绑定源码。
