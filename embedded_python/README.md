# Corona Engine — Embedded Python runtime

`embedded_python` 是嵌入引擎进程的 Python 运行时。它只做三件事：

1. **宿主**：给 C++ 两个入口（`main.run` / `main.loop`），跑生命周期与看门狗；
2. **场景读写**：把进程级动态函数表（`scene.*` / `actor.*` / `camera.*` / `model.*`）包成
   Python 函数，供脚本与测试调用；
3. **存档库**：`project.json` 工程、JSON 场景与外部场景（Mitsuba / PBRT）的解析、校验、原子写盘。

它**不再**是编辑器后端：没有 Web 服务、没有 JSON 信封、没有服务注册表。

## 游戏脚本读取键鼠

游戏和编辑器 Play 都通过 `ctx.input` 提供当前脚本帧的设备状态。下面的手写模块只观察输入，具体操作由项目决定。

```python
def tick(ctx, dt):
    inputs = ctx.input
    if inputs.keys.pressed("F3"):
        ctx.log("F3 down")
    if inputs.buttons.held("right"):
        ctx.log(f"delta={inputs.mouse_delta}")
    if inputs.wheel != (0.0, 0.0):
        ctx.log(f"wheel={inputs.wheel}")


HANDLERS = {"tick": [tick]}
```

- `keys` 和 `buttons` 均可查询 `pressed(code)`、`held(code)` 和 `released(code)`。同一帧点按后，按下和释放同时为真，持续按住为假。查询不会消费输入。
- 键码沿用 `KeyA`、`Digit1`、`ShiftLeft` 等名称，支持 `F1` 到 `F24`、导航键、标点和数字小键盘。未命名的 SDL 键用 `Scan` 加扫描码数字。鼠标按键为 `left`、`middle`、`right`、`x1`、`x2`。
- `mouse_position` 保留最近一次移动或按钮事件的位置。相对鼠标模式下请用 `mouse_delta`。位移和滚轮 `wheel` 各自累加为二维元组，每个脚本帧重新计数。
- `events` 按队列顺序返回本帧的只读事件。连续鼠标移动会合并，保留总位移和末次位置。现有按键或鼠标回调只能看到当时已处理的事件，在 `tick` 中可读取完整一帧。
- 主窗口失焦或最小化会清除输入，并让当帧的 `cancelled` 为真，不合成按键释放。暂停、读档、重开也清除输入。游戏脚本无需自行调用 `input_take()`，否则会提前取走其他脚本的事件。

### 物理键、逻辑键与文字

- `ctx.input.scancodes.held("W")` 按物理键位查询，也可用 SDL 扫描码数字 `26`。同样支持 `pressed` 和 `released`。名称取自 SDL，例如 `Left Shift`。未命名键用 `Scan` 加数字。
- `ctx.input.keys.held("KeyZ")` 按当前键盘布局查询。在法式 AZERTY 键盘上，它和上面的物理 W 可以同时成立。按键事件中的 `code` 是逻辑键码，`key` 是 SDL 键名，`scancode` 和 `scancode_id` 是物理名称和编号。没有物理信息的合成事件不会推测扫描码。
- 需要接收文字时调用 `ctx.input.start_text_input()`，结束时调用 `ctx.input.stop_text_input()`。SDL 在下一次窗口事件循环处理请求。用 `text_active` 查询请求状态。开启后按键仍可查询，内置键盘移动与默认 E、Esc 快捷键暂停处理。窗口失焦、切换到菜单、读档和停止游戏会关闭文字输入。
- `ctx.input.text` 是当前帧按顺序拼接的 Unicode 提交文本，下一帧清空。只包含输入法已确认的文字，退格、方向键等仍从按键接口读取。若需逐次处理提交，可遍历 `ctx.input.events` 中 `kind == "text"` 的事件并读取 `text` 字段。

```python
def start(ctx):
    ctx.input.start_text_input()


def tick(ctx, dt):
    if ctx.input.text:
        ctx.log(ctx.input.text)
    if ctx.input.keys.pressed("Escape"):
        ctx.input.stop_text_input()


HANDLERS = {"start": [start], "tick": [tick]}
```

## 入口

```python
import main

main.run()    # 初始化运行时，立即返回
main.loop()   # 在自己的线程上进入帧循环，直到宿主请求停止
```

C++ 只按名字解析这两个入口，别处不再有 C++ → Python 的调用（见
[python_api.cpp](../src/systems/script/python/python_api.cpp)）。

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
  （`src/sdk_bridge`）是唯一 owner。编辑器脚本用的 `CoronaEngine.scene.*` 同样由注册表生成。
- **端到端验证**：`CoronaEngine` 命名空间与 C++ 动态函数表除了静态名字守卫，还有
  [tests/sdk/test_python_sdk_smoke.cpp](../tests/sdk/test_python_sdk_smoke.cpp) 跑真实引擎 +
  嵌入式 CPython，用 `CoronaEngine.scene.create(...)` 建场景/建 Actor 并回读。
- **archive 不依赖原生模块**：`archive/` 不 import `host/` 或 `bridge.py`，可单独测试。

## MCP（可选）

打开存档后，在编辑器顶部「助手」旁点击「开启 MCP」或「关闭 MCP」。开关作用于当前引擎进程，
无需重启，不写入存档。关闭会断开客户端并释放外部 Agent 的编辑占用。重新开启后客户端需要重连。
默认关闭。需要自动启动的环境可继续设置 `CORONA_MCP=1`（或 `true` / `yes` / `on`）。
工具清单见 [mcp_server/tools.py](mcp_server/tools.py)。

- 默认**HTTP**传输：`http://127.0.0.1:8765/mcp`（`CORONA_MCP_HOST` / `CORONA_MCP_PORT` 可改）。
  编辑器里不用 stdio：宿主把 `sys.stdout` 接管到了日志，C++ 日志也占着控制台，没有干净的协议流；
  `CORONA_MCP_TRANSPORT=stdio` 只留给自己拥有进程 stdio 的测试宿主。
- 监听失败时将鼠标悬停在「MCP 重试」查看原因，排除问题后点击重试。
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
