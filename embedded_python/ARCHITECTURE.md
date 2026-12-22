# Editor Architecture

## 三层职责

| 层 | 负责 | 不负责 |
|---|---|---|
| C++ | 场景/Actor/资源的当前内存值、渲染、帧边界 | 存档格式、文档读写 |
| 场景 SDK 桥（`src/host/scene_bridge`） | 把 `Corona::Sdk` 暴露成进程级动态函数，参数校验与 JSON 形状 | 业务编排 |
| Python | 宿主入口、生命周期、动态函数封装、存档解析/校验/写盘 | 场景事实、帧推进、渲染 |

Python 不持有场景：它调用的每个读操作都回到 C++，每个写操作都入队等宿主线程落地。

## 两个 Python 面

| 面 | 谁装 | 谁调 |
|---|---|---|
| 宿主支持：`send_log`、`python_runtime_phase`、`should_stop` | `host_support_bindings.cpp`（经 `cp_host_api` 访问宿主日志、邮箱、输入与窗口服务） | `host/logging.py`、`host/lifecycle.py`、`host/native.py` |
| 场景接口：`dynamic_call`、`dynamic_functions` + 运行期生成的命名空间 | `dynamic_bindings.cpp`（经 `cp_host_api` 枚举/调用宿主 `DynamicFunctionRegistry`，生成 `CoronaEngine.scene/actor/camera/model/engine`） | 编辑器脚本直接 `import CoronaEngine`；MCP 工具经 `bridge.py` |

第三面（`CoronaEngine.script` 引擎对象模型）随脚本运行时删除；没有 submodule。

Python/Script 现在是宿主通过 `CoronaEngine.json` 加载的外部模块：`corona_python_plugin`
持有嵌入解释器与 `python-runtime/`，只通过 `include/CoronaEngineC.h` 中的 C 插件 ABI 与
`cp_host_api` 通信，不包含也不链接引擎 C++ 库。动态函数注册表、信号邮箱、输入队列和窗口
请求仍由宿主拥有；`src/host/plugin_host` 负责加载模块、转发服务，并把插件系统回调接入
`Kernel::ISystem`。这样 Python 运行时可以独立升级/打包，而场景桥和编辑器桥的语义不变。

`src/host/scene_bridge` 在宿主初始化时由 `register_scene_bridge()` 注册（见
`src/host/player_modules.cpp` 与 `src/host/editor_modules.cpp`），因此 Python 启动后可见全部
`scene.*` / `actor.*` / `camera.*` / `model.*`。编辑器专用的 `editor.signal` /
`editor.results` 由 `src/host/editor_bridge` 的 `register_editor_bridge()` 注册，不属于场景桥。
`dynamic_bindings.cpp` 把这些名字按
`.` 拆成命名空间，编辑器脚本直接 `import CoronaEngine` 即可调 `CoronaEngine.scene.create(...)`；
`bridge.py` 是给需要 `BridgeError` 错误码的 Python 代码用的薄出口，没装桥时抛
`BridgeError("NATIVE_UNAVAILABLE")`，而不是静默失败。

## 目录与依赖方向

```
main.py → host/bootstrap.py → host/lifecycle.py, host/loop.py, host/native.py
host/mcp.py → mcp_server/server.py → mcp_server/tools.py → bridge.py → host/native.py
编辑器脚本 → CoronaEngine.scene/actor/camera/model/engine（dynamic_bindings.cpp 生成）
archive/*                          （不 import host 或 bridge：纯数据层）
```

`mcp_server/` 是可选面：只有 `CORONA_MCP` 打开时才被 `host/mcp.py` 导入，且只经
`bridge.py` 调动态函数，不直接碰原生模块。它不改变宿主入口，也不给 Python 加第三个入口。

宿主不 import `bridge` 或 `archive`：入口只负责起停，不替调用方编排。
（例外：`host/mcp.py` 在启用 MCP 时会间接导入 `mcp_server/`，它仍然不 import `bridge`。）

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
  `corona-mcp` daemon 线程跑 FastMCP；两个线程都通过 `bridge.py` / `CoronaEngine` 调动态函数，
  Python 侧由 GIL 串行。
- 写操作返回后要等宿主线程下一次 `tick()` 才落地；`scene.create` 返回的 id 立即可用，
  但读到的是上一次提交值。
- Python 里的任何缓存都只是任务状态，不是场景事实。

## 不做的事

- 不定义 Web → Python 的传输：前端 JSON 契约与队列绑定属于下一轮，由 C++ 侧决定。
- 不在 Python 里推进帧。
- 不提供第二份接口描述：函数名与参数形状的 owner 是 `src/host/scene_bridge`、`src/host/editor_bridge` 与绑定源码。
