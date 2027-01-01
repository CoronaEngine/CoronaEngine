# Corona Engine — Embedded Python runtime

`plugins/python/scripts` 是 Python 插件的脚本根目录。宿主通过 `main.run` 和 `main.loop` 启动游戏、编辑器或命令行会话。安装后脚本仍位于 `CabbageEditor/`。

## 目录

| 目录 | 职责 | Player 打包范围 |
|---|---|---|
| `host/` | 启动、生命周期、帧循环、原生接口及 UI 通信 | 除 MCP 启动模块 |
| `config/` | 路径、应用与运行时配置 | 全部 |
| `game/` | 游戏会话、控制器、存档路径、输入及碰撞 | 全部 |
| `blueprint/` | 节点目录、代码生成、运行时与编辑器服务 | 除 `service.py` |
| `shared/` | 工程服务、信号、接口注册表及错误类型 | 全部 |
| `archive/` | 工程和场景的解析、校验、写盘与外部格式导入 | 全部 |
| `editor/` | Play 会话、编辑事务、协作、场景工具及打包 | 不打包 |
| `ui/` | 控件目录、页面生成及文档编辑 | 不打包 |
| `mcp_server/` | FastMCP 服务及工具 | 不打包 |
| `tests/` | 插件内部测试 | 不打包 |

新增模块放入对应包，使用包路径导入。包入口保持轻量，避免导入时启动编辑器服务。根目录的 `blueprint_runtime.py` 保留已生成脚本使用的导入名，实际执行逻辑位于 [blueprint/runtime.py](blueprint/runtime.py)。

打包范围以 [player-files.txt](../player-files.txt) 为准。游戏内的 UI 由已生成的页面和 `host/ui_rpc.py` 通信。修改蓝图或 UI 目录后，可以在本目录执行 `python -m blueprint.catalog` 和 `python -m ui.catalog` 检查预览数据。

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
- `mouse_position` 保留最近的窗口逻辑坐标，滚轮和窗口几何变化也会刷新位置。相对鼠标模式下请用 `mouse_delta`。位移和滚轮 `wheel` 各自累加为二维元组，每个脚本帧重新计数。
- `events` 按队列顺序返回本帧的只读事件。连续鼠标移动会合并，保留总位移和末次位置。现有按键或鼠标回调只能看到当时已处理的事件，在 `tick` 中可读取完整一帧。
- 主窗口失焦或最小化会清除输入，并让当帧的 `cancelled` 为真，不合成按键释放。暂停、读档、重开也清除输入。游戏运行时统一调用 `CoronaEngine.input.take()`，项目脚本直接读取 `ctx.input`，避免提前取走其他脚本的事件。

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

### 脚本独占控制

在项目的 `game.json` 写入以下配置即可关闭内置角色控制器、跟随相机、交互和菜单快捷键。此时无需提供 `player`，鼠标默认使用绝对坐标。脚本仍能读取所有设备状态。

```json
{"input": {"defaults": false}}
```

旧项目省略 `input` 时沿用原行为。需要保留示例控制器时，保留原有的 `player` 等配置，并添加以下字段。

```json
{
  "input": {
    "mouse_mode": "absolute",
    "bindings": {"forward": ["ArrowUp"], "interact": ["KeyF"], "menu": []}
  }
}
```

示例控制器支持 `forward`、`back`、`left`、`right`、`run`、`jump`、`menu`、`interact`。每项为逻辑键码列表，空列表表示停用，省略时使用原有绑定。控制器只在相对模式下用鼠标转动相机。关闭控制器也会停用依赖它的触发器轮询。

在 `game.json` 顶层设置 `"face_camera": true`，示例控制器会在每次移动提交时使用相机当前的水平朝向作为转身目标。物理系统限制转速。俯仰、横移和后退不会改变转身目标。默认关闭。

未开启自动跟随时，启用示例控制器的项目可以在 `tick` 中调用 `ctx.controller.face(yaw)`，以弧度指定角色在世界坐标系中的朝向。0 朝 +Z，正 π/2 朝 +X。转身由下一次物理移动提交，`ctx.controller.facing_yaw` 读取已完成的朝向。模型正面与 +Z 不一致时，在 `game.json` 顶层配置 `model_front_yaw`，例如 WolfDemo 的正面是 -Z，偏移为 π。控制器未启用时 `ctx.controller` 为 `None`。

### 鼠标与视口

```python
def start(ctx):
    mouse = ctx.input.mouse
    mouse.mode = "absolute"
    mouse.visible = True
    mouse.confined = False
    mouse.cursor = "crosshair"
    mouse.set_position(400, 300)

def tick(ctx, dt):
    mouse = ctx.input.mouse
    if mouse.inside_viewport and ctx.input.buttons.pressed("left"):
        ctx.log(f"viewport={mouse.viewport_position} uv={mouse.normalized_position}")

HANDLERS = {"start": [start], "tick": [tick]}
```

- `mode` 支持 `absolute` 和 `relative`。相对模式自动隐藏光标，使用 `delta` 读取位移。仅绝对模式支持 `set_position(x, y)`。
- `cursor` 支持 `default`、`pointer`、`text`、`crosshair`、`wait`、`move`、`resize_ew`、`resize_ns`。自定义光标使用 `set_cursor_rgba(width, height, rgba, hot_x=0, hot_y=0)`，传入连续 RGBA8 字节，宽高各为 1 到 256，热点位于图内。平台无法创建时回退到默认光标。
- 属性表示请求值。独立 Player 在主窗口获得焦点时于 SDL 线程应用设置。失焦或进入菜单时释放鼠标，恢复后重新应用。停止游戏清除设置。编辑器 Play 共享窗口，光标、锁定和定位由编辑器管理。
- `position` 单位为窗口逻辑坐标，`pixel_position` 为窗口像素坐标。默认视口覆盖整个窗口。嵌入或留黑边时用 `set_viewport(x, y, width, height)` 指定逻辑矩形，布局变化时更新，`reset_viewport()` 恢复默认。原点在左上角，Y 向下。
- `viewport_position` 为相对视口左上角的逻辑坐标。`normalized_position` 除以视口宽高，视口外不截断，尺寸未知时返回 `None`。`inside_viewport` 排除右边界和下边界。映射到渲染目标时用归一化坐标乘目标分辨率。

### 修饰键与事件快照

`ctx.input.modifiers` 提供 `ctrl`、`shift`、`alt`、`meta`、`caps_lock`、`num_lock` 和 `scroll_lock`。同帧按下并松开组合键时请读事件自己的快照。

```python
def key_down(ctx, event):
    if event["modifiers"]["ctrl"] and event["code"] == "KeyS":
        ctx.log(f'Ctrl+S @ {event["timestamp_ns"]}')

HANDLERS = {"key_down": [key_down]}
```

键鼠回调与 `ctx.input.events` 都提供 `source`、`timestamp_ns`、`window_id`、`device_id`、`modifiers`、`repeat` 和 `clicks`。SDL 时间戳为单调纳秒，合并移动使用最后一个采样的时间。合成事件缺少时间或设备标识时用 0。自动重复默认过滤，设置 `ctx.input.key_repeat = True` 后可在 `events` 读取重复样本，不会重复触发按下边沿或快捷键。

### 自动化输入与回放

在游戏线程使用 `ctx.input`。真实输入、注入和回放都会进入同一套状态更新、脚本回调和默认控制器。无需替换游戏运行时的队列函数。

```python
def route(ctx):
    inputs = ctx.input
    inputs.live_enabled = False
    try:
        inputs.start_recording()
        inputs.inject_many([
            {"kind": "keyDown", "code": "KeyW", "scancode": "W", "scancode_id": 26},
            {"kind": "mouse", "event": "move", "dx": 32, "dy": 0},
        ])
        inputs.inject({"kind": "keyUp", "code": "KeyW", "scancode": "W", "scancode_id": 26},
                      frame=inputs.frame_id + 3)
        for _ in range(3):
            yield 0.0
        clip = inputs.stop_recording()
        inputs.play(clip)
        while inputs.replaying:
            yield 0.0
    finally:
        inputs.live_enabled = True

HANDLERS = {"start": [route]}
```

- `inject(event)` 和 `inject_many(events)` 默认安排到下一帧。可传绝对帧号 `frame`，必须大于当前 `frame_id`。同帧先处理原生事件，再按提交顺序处理注入。最多安排 4096 个待处理事件。批次校验失败不会写入部分事件。
- 事件沿用 `ctx.input.events` 的字段。键盘使用 `keyDown / keyUp` 和 `code`，按需提供扫描码、设备 ID、时间戳及修饰键。鼠标使用 `kind="mouse"` 和 `event="move / down / up / wheel"`，按下和释放须提供 `button`。文字使用 `kind="text"` 和 `text`，需要先开启文字输入。`kind="reset"` 模拟取消输入。脚本收到的 `sequence` 在本次会话中递增，`frame_id` 表示实际派发帧。
- `live_enabled=False` 用于测试时隔离真实输入，切换时清除按住状态。回放自动隔离真实输入。原生失焦、队列溢出重置仍然有效，会终止回放。切换菜单、读档和停止游戏都会取消待注入事件及回放。
- `start_recording()` 从下一帧开始录制，含起始按住状态、鼠标位置、视口、模式、空帧、事件和相对时间。`stop_recording()` 返回字典，传入文件路径时同时保存 UTF-8 JSON，格式为 `corona.input/1`。录制期间数据保存在内存中，可能含已提交文字，请避免录入敏感信息。
- `play(clip)` 接受字典或文件路径，每次更新播放一个录制帧。`play(clip, speed=1.0)` 按录制时间播放，2.0 为双倍速，低帧率时一次更新可分发多帧事件。`pause_replay()` 只暂停输入推进，保持按住状态，游戏逻辑仍然运行。`step_replay()` 下一次更新前进一帧后保持暂停，`resume_replay()` 继续，`stop_replay()` 清除回放状态并恢复原鼠标模式、视口和文字输入设置。自然结束时最后一帧仍可查询，下一次更新清理。
- 回放复现输入。需要复现实验环境时，另外还原场景、游戏存档、时间步和随机种子。不同物理调度可能产生不同结果。

### 输入统计

按需读取 `s = ctx.input.stats`。原生计数是进程累计值，注入及回放有单独计数。

| 字段 | 含义 |
|---|---|
| `queue_size / capacity / queue_peak` | 队列当前长度、上限、历史峰值 |
| `events_received / events_processed` | 原生收到及出队交付的事件数，交付中包括自动重置 |
| `events_merged / events_dropped / overflow_resets` | 合并、丢弃（含过期事件）和溢出重置次数 |
| `latency_ms` | 最近一次非空出队中最早交付样本的排队毫秒数，合并移动从首个样本计时 |
| `processing_time_ms` | 最近一次脚本输入处理耗时，包含出队和输入回调，不含后续物理更新和 tick |
| `pending / injected / replayed` | 待注入数、已注入和已回放事件数 |

原生队列容量为 4096。达到 3072 后仍允许合并相邻鼠标移动，丢弃无法合并的新移动和按键自动重复，为按键边沿和文字保留空间。达到上限后再收到关键事件时，清空积压，先派发 `reset` 再处理新事件。此时部分边沿会丢失，脚本可检测 `cancelled` 和 `overflow_resets`。

## 入口

```python
import main

main.run()    # 初始化运行时，立即返回
main.loop()   # 在自己的线程上进入帧循环，直到宿主请求停止
```

C++ 只按名字解析这两个入口，别处不再有 C++ → Python 的调用（见
[python_api.cpp](../src/python/python_api.cpp)）。

## 边界

- **Python 不推进帧**：`tick()` / `pump_ui()` 都由宿主线程调用；Python 的写入入队，由 DAG 边界
  落地，Python 只读已发布快照。
- **接口来源**见 [API_OWNERSHIP.md](API_OWNERSHIP.md)。`SdkProjectServiceTests` 使用真实引擎验证反射绑定、蓝图目录和 MCP 工具。
- **archive 不依赖原生模块**：`archive/` 不 import `host/` 或 `bridge.py`，可单独测试。

## MCP（可选）

打开存档后，在编辑器顶部「助手」旁点击「开启 MCP」或「关闭 MCP」。开关作用于当前引擎进程，
无需重启，不写入存档。关闭会断开客户端并释放外部 Agent 的编辑占用。重新开启后客户端需要重连。
默认关闭。需要自动启动的环境可继续设置 `CORONA_MCP=1`（或 `true` / `yes` / `on`）。
通过 `tools/list` 读取当前工具，通过 `blueprint_catalog` 查询蓝图目录。
游戏 UI 可用 `ui_get_schema`、`ui_create_widget`、`ui_update_widget`、`ui_delete_widget` 和 `ui_render`，详见 [UI 控件与 MCP 编辑](API_OWNERSHIP.md#ui-控件与-mcp-编辑)。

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
- [host-plugins.md](../../../docs/host-plugins.md)：跨层契约快照。

## 历史

`api/`、`backend/`、`CoronaCore`、`CoronaPlugin`、`utils/`、`scripts/`、`script_runtime/`、
`plugins/` 与 `runtime/` 已删除；Web → Python 的桥（dispatcher、服务队列、`WebBridgeService`）
随 Web 面一起删除，不提供兼容层。新增代码不得重新引入这些路径或名字。
