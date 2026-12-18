# CoronaEngine 跨线程通信与共享状态清单

- 盘点时间：2026-12-17
- 代码基线：`feat/scene-command-pipeline` @ `1e395bbe`
- 性质：当前实现盘点，不是目标设计。
- 范围：Engine C++ 内部的跨线程命令、快照、事件、请求/应答、拥有者线程回调、邮箱和直接共享状态。
- 不包含：主线程内部 SDL/CEF/ImGui 事件循环、CEF/JS 同步 bridge 调用、外部网络协议细节、操作系统信号。
- 统计口径：有独立类型、使用 `Kernel::CommandBuffer` 的跨线程命令通道；同一机制下的内部锁和纯状态标志不逐字段展开。

> 后续修改通信结构时，请同步更新本文的计数、表项和例外说明。文中的源码链接均相对于本文件所在目录。

## 速览

| 类别 | 当前实现 |
|---|---|
| `Kernel::CommandBuffer` 命令通道 | **13 个**：`EngineRuntime` 拥有全部 13 个；`SceneRuntime` 拥有 9 个（8 个场景通道 + 截图通道）；无上下文时保留静态回退 |
| 其他命令缓冲 | [SharedDataHub](<../src/shared_data_hub.h>) 内部 3 个 |
| 自定义同步边界 | [SyncBoundaryChannel](<../src/systems/network/sync_boundary.h>) 1 个 |
| 只读快照 | 7 个 `SnapshotChannel` |
| 事件 | `EventStream` 基础设施；当前主要在关闭事件上使用 |
| 编辑器信号 | [Editor::SignalMailbox](<../src/systems/common/editor_signal.h>) |
| 其他队列/邮箱 | Python 运行时请求队列、输入事件队列、CEF 主线程任务队列、网络待处理队列等 |
| 拥有者线程任务 | tick boundary 任务/钩子、DAG 生命周期钩子、Mechanics 回调等 |
| 直接共享状态 | 多组 mutex 保护的 map、标量、原子标志和独立同步原语 |

## 1. 线程与所有权

| 角色 | 主要职责 |
|---|---|
| 主线程 / UI 线程 | SDL、CEF、ImGui；`EngineRuntime::pump_ui()` 泵 `UiSystem`；主线程任务队列；引擎控制和退出标志 |
| DAG 线程（`SystemsThread`） | ECS `World`；场景系统的 DAG 节点（Mechanics、Geometry、Acoustics、Optics、Display）；tick 边界；大多数拥有者线程命令应用 |
| Script 线程 | Python runtime；消费输入事件和编辑器信号；通过 SDK/命令通道提交引擎操作 |
| Network 线程 | `NetworkSystem` 更新；网络 I/O、同步状态处理和网络待处理队列 |
| Utility `ThreadPool` | 异步计算任务；通过 `std::future` 返回结果（资源导入、几何/LOD、GPU 相关工作等） |
| 静态回退实例 | 未注册进当前 `RuntimeContext` 时，通道、mailbox、输入队列、`ThreadPool`、`SyncBoundaryChannel` 等使用进程实例；用于测试和装配前路径 |

`EngineRuntime` 通过 `RuntimeContext` 注册了全部 13 个命令通道、`Editor::SignalMailbox`、输入事件队列、`ThreadPool`、`SyncBoundaryChannel` 和共享生命周期状态 `Kernel::CommandBoundary`；`SceneRuntime` 注册 9 个命令通道（8 个场景通道 + 截图通道）和 `ThreadPool`。这些对象在未注册进当前上下文时仍回退到进程实例。`SharedDataHub` 也是运行时拥有的对象；它内部的命令缓冲和快照随它一起销毁。

对应代码入口：

- [engine.cpp](<../src/engine.cpp>)
- [scene_runtime.cpp](<../src/scene_runtime.cpp>)
- [runtime_support.cpp](<../src/runtime_support.cpp>)：`SceneCommandPipeline` 的当前实现位置
- [structural_commands.h](<../src/ecs/structural_commands.h>)：`CommandBoundary` 的当前定义位置
- [command_buffer.h](<../src/kernel/command/command_buffer.h>)：`CommandBuffer` 与 `CommandTicket`

## 2. 命令通道（13 个）

13 个通道都由 `EngineRuntime` 的 `RuntimeContext` 拥有，其中 `SceneRuntime` 也拥有 8 个场景通道和截图通道；每个类在无上下文时仍保留静态回退。所有表项都是跨线程入站命令，生产线程只入队，拥有者线程消费。

| 命令通道 | 所有权 | 消费位置 | 队列策略 | 用途与完成语义 |
|---|---|---|---|---|
| [StructuralCommandChannel](<../src/ecs/structural_commands.h>) | RuntimeContext | DAG tick 边界第 1 阶段 | FIFO | 创建/销毁 ECS 实体，建立 actor/camera/scene 关系；创建可同步等待票据，也可非阻塞返回票据；销毁走延迟队列 |
| [SceneCommandChannel](<../src/systems/geometry/scene_commands.h>) | RuntimeContext | DAG tick 边界第 2 阶段 | FIFO | 场景成员、活动相机、场景状态、场景环境绑定；不等待 |
| [MechanicsStructuralChannel](<../src/systems/mechanics/mechanics_structural_commands.h>) | RuntimeContext | DAG tick 边界第 3 阶段 | FIFO | Mechanics 碰撞/OnMove 回调绑定；注册顺序有意义；不等待 |
| [EnvironmentCommandChannel](<../src/systems/optics/environment_commands.h>) | RuntimeContext | DAG tick 边界第 4 阶段 | LatestWins，按字段合并 | 全局环境参数：太阳、天空、重力、地面、固定步长、曝光、光照配置等；应用后发布环境快照 |
| [GeometryCommandChannel](<../src/systems/geometry/geometry_commands.h>) | RuntimeContext | `GeometrySystem::update` 开头 | FIFO | 本地坐标修正、IK 链、模型节点状态/override；不等待 |
| [MechanicsCommandChannel](<../src/systems/mechanics/mechanics_commands.h>) | RuntimeContext | `MechanicsSystem::update` 开头 | LatestWins，按字段合并 | 质量、弹性、阻尼、刚体类型、线性/角锁；不等待 |
| [OpticsCommandChannel](<../src/systems/optics/optics_commands.h>) | RuntimeContext | `OpticsSystem::update` 开头 | LatestWins，按字段合并 | 可见性、光照开关、材质标量、材质 override、Principled、MediumInterface；不等待 |
| [AcousticsCommandChannel](<../src/systems/acoustics/acoustics_commands.h>) | RuntimeContext | `AcousticsSystem::update` 开头 | 状态更新 LatestWins；播放/停止各一条 FIFO | 音频状态、播放请求、停止请求；不等待 |
| [OpticsScreenshotCommandChannel](<../src/systems/optics/optics_commands.h>) | EngineRuntime + SceneRuntime | `OpticsSystem::update` | FIFO | 截图请求；携带 `CommandTicket` |
| [OpticsFrameCommandChannel](<../src/systems/display/display_frame_commands.h>) | EngineRuntime | `DisplaySystem::update` | LatestWins，按 surface | Optics 渲染帧交接给 Display；无应用级回执 |
| [UIFrameCommandChannel](<../src/systems/display/display_frame_commands.h>) | EngineRuntime | `DisplaySystem::update` | LatestWins，按 surface | UI/Vulkan 帧交接给 Display；保留首次上屏 ticket |
| [DisplaySurfaceCommandChannel](<../src/systems/display/display_surface_commands.h>) | EngineRuntime | `DisplaySystem::update` | FIFO | surface 注册/移除；携带注册/移除 ticket |
| [UiCommandChannel](<../src/systems/ui/ui_commands.h>) | EngineRuntime | `UiSystem::update`（主线程 pump） | FIFO | 请求显示主窗口；不等待 |

前四个场景写入通道由 [SceneCommandPipeline](<../src/runtime_support.cpp>) 按固定顺序应用：

```text
Structural -> Scene -> MechanicsStructural -> Environment
```

## 3. 其他命令缓冲和同步边界

不属于上面的 13 个独立 Channel 类型，但同样是跨线程写入入口。

| 名称 | 所有权 | 消费方 | 策略与说明 |
|---|---|---|---|
| `SharedDataHub::transform_updates_` | SharedDataHub（RuntimeContext） | `OpticsSystem::update` | `TransformUpdateCommand`，LatestWins |
| `SharedDataHub::camera_moves_` | SharedDataHub（RuntimeContext） | `OpticsSystem::update` | `CameraMoveCommand`，LatestWins |
| `SharedDataHub::camera_releases_` | SharedDataHub（RuntimeContext） | `OpticsSystem::update` | `CameraReleaseCommand`，FIFO |
| [SyncBoundaryChannel](<../src/systems/network/sync_boundary.h>) | EngineRuntime | 结构命令 tick 边界的额外任务 | 网络同步边界。出站帧请求和身份构建请求使用结构命令的 `await`；入站远端写入是自定义 keyed 队列，不等待；DAG 停止时由 stop task 清空 |

## 4. 只读快照（7 个）

统一机制是 [SnapshotChannel](<../src/kernel/command/snapshot_channel.h>)：

- 拥有者线程发布整份不可变快照；
- 读者拿 `shared_ptr<const Snapshot>`，读到的是一整个 tick 的状态；
- 没有队列、没有丢弃、没有回执、没有等待；
- 读者不能写回。

| 快照状态 | 发布者 | 典型读者 | 备注 |
|---|---|---|---|
| CameraSnapshot | `OpticsSystem` | SDK/编辑器/脚本 | `camera_view()` 叠加待处理相机姿态；创建相机时由结构命令 owner 路径播种初始快照，SDK 不再直接发布 |
| TransformSnapshot | `OpticsSystem` | SDK/编辑器/脚本 | `transform_view()` 叠加待处理的变换命令 |
| GeometrySceneSnapshot | `GeometrySystem` | SDK/编辑器 | 几何节点、IK 等只读投影 |
| MechanicsSnapshot | `MechanicsSystem` | SDK/编辑器/脚本 | `mechanics_view()` 叠加待处理命令 |
| OpticsSnapshot | `OpticsSystem` | SDK/编辑器 | `optics_view()` 叠加待处理命令 |
| EnvironmentSnapshot | tick 边界的环境应用阶段 | SDK/编辑器 | 环境命令应用后发布 |
| AcousticsSnapshot | `AcousticsSystem` | SDK/编辑器/脚本 | `acoustics_view()` 叠加待处理命令 |

前三个由 `SharedDataHub` 持有；后四个分别是领域通道的成员（运行时装配时随通道实例存活）。

## 5. 事件、邮箱和其他请求队列

| 机制 | 实现 | 方向与用途 | 等待/完成语义 | 生命周期 |
|---|---|---|---|---|
| EventStream | [i_event_stream.h](<../src/kernel/event/i_event_stream.h>) | 发布/订阅的异步事件队列；当前业务代码主要用于 `EngineShutdownEvent`，由系统/Display 发布、EngineRuntime 订阅 | 订阅端提供 `try_pop`、`wait_for`、`wait`；事件本身没有命令结算 | KernelContext 中的事件注册表 |
| Editor SignalMailbox | [editor_signal.h](<../src/systems/common/editor_signal.h>) | 编辑器页面提交 `(name, payload)`，Python runtime 通过 `take()` 取走并 `settle(id, ok, json)`，页面再 `drain_results()` 取回 | 异步 request/result；按 `id` 匹配；不阻塞 | EngineRuntime 拥有；无上下文时静态回退 |
| PythonRuntimeCoordinator | [python_runtime_coordinator.h](<../src/systems/script/python/python_runtime_coordinator.h>) | 其他线程向 Python runtime 线程提交 `ServiceCall`、`Callback`、`LifecycleControl`；内部有队列、pending ticket、取消和终止状态 | `submit()` 返回 ticket；支持带 timeout 的 `wait`，也支持无 deadline 的 `wait` | 随 Python API/脚本运行时 |
| 输入事件队列 | [script_input.h](<../src/systems/script/script_input.h>) | ImGui/SDL 输入线程 → Python runtime | 入队后不等待；可附带有效性检查回调，消费者 drain 时过滤失效事件 | EngineRuntime 拥有；无上下文时静态回退 |
| BrowserManager 主线程任务 | [browser_manager.h](<../src/systems/ui/cef/browser_manager.h>) | 其他线程向 CEF/UI 主线程投递 `std::function<void()>`；例如 DAG 侧 GPU 拾取完成后的收尾 | 不等待；主线程 `BrowserManager::update()` 每次取一批执行 | CEF/UI 生命周期 |
| NetworkSystem 待处理队列 | [network_system.h](<../src/systems/network/network_system.h>) | 网络线程和 UI/编辑器线程之间共享 Actor 创建、变换、删除、状态、场景快照、文件传输、全量同步等待处理数据 | 不等待；`pending_mutex` 保护，UI 线程通过 `process_pending_*` 消费 | NetworkSystem 生命周期 |
| SurfaceFrameGate / SurfaceCompletionTicket | [surface_frame_gate.h](<../src/systems/display/surface_frame_gate.h>)、[ui_surface_lifecycle.h](<../src/systems/ui/ui_surface_lifecycle.h>) | surface 帧租约与异步销毁的静默协调；surface 注册、首次上屏、移除的完成回执 | `Kernel::CompletionSlot` 一次性完成 + deadline ticket | 随 surface 操作及 UI/Display 生命周期 |
| ThreadPool / Resource future | [thread_pool.h](<../src/concurrency/thread_pool.h>)、[resource_manager.h](<../src/resource/resource_manager.h>) | 引擎内异步任务的提交与结果传递；例如资源导入、几何/LOD、GPU 碰撞 | `std::future` 等待；错误和取消由各自任务协议决定 | ThreadPool 由 EngineRuntime/SceneRuntime 拥有，无上下文时静态回退；资源管理器随运行时 |

## 6. 拥有者线程任务与回调

这些入口没有独立的命令队列语义，但会在拥有者线程执行，属于必须显式管理的跨线程协作面。

| 机制 | 注册位置 | 执行时机 | 说明 |
|---|---|---|---|
| tick boundary hook | EngineRuntime / SceneRuntime | DAG 线程每帧边界 | 当前统一调用 `SceneCommandPipeline`，由其应用前四个阶段 |
| `add_tick_boundary_task` | NetworkSystem 当前注册 | DAG 线程、结构命令应用之后 | 网络同步的边界收尾/序列化任务 |
| `add_tick_boundary_stop_task` | NetworkSystem 当前注册 | DAG 停止路径 | `reset_sync_boundary_state` 清空同步边界队列 |
| DAG start/stop hooks | EngineRuntime / SceneRuntime | DAG 线程启停 | `StructuralCommandChannel` 的 owner 生命周期入口 |
| Mechanics 回调绑定 | SDK/脚本经 `MechanicsStructuralChannel` | DAG 线程，实体创建/注册后 | 碰撞回调和 OnMove 回调；回调对象由 Mechanics 设备持有 |
| CEF/网络 peer 回调 | CEF、ENet/NetworkSystem | 各自所属线程 | 不自动切换到 DAG 线程；需要 DAG 访问时走 SyncBoundary 或命令通道 |

## 7. 等待与完成语义

| 机制 | 等待方式 | 失败/超时语义 |
|---|---|---|
| 结构命令创建（`StructuralRequest` / `CommandTicket`） | 等待拥有者线程实际应用并结算；按心跳切片检查进度 | 默认 10s 无进展预算，最大 120s；DAG 停止或无进展闩锁时失败；慢 tick 不失败 |
| 结构命令异步提交 | 调用方拿 ticket；可自行等待或只查询 | 停机、闩锁、队列满时立即返回已失败 ticket；拥有者应用后结算 |
| SyncBoundary 出站帧请求 | 复用结构命令 `await` | 与结构命令相同的 no-progress/停止/闩锁规则 |
| PythonRuntimeTicket | 带 timeout 或无 deadline 的等待 | 队列满、运行时停止、取消、超时都由协调器结算 |
| SurfaceCompletionTicket / UiSurfaceLifecycle | deadline 等待 | 注册/移除/首次上屏成功、失败或取消 |
| OpticsScreenshot 请求 | `CommandTicket` ready/result | 结果由截图完成/失败回填；SDK 通过 `screenshot_state()` 轮询 |
| EventStream 订阅 | `try_pop` / `wait_for` / `wait` | 取决于订阅队列，不涉及命令票据 |
| ThreadPool / Resource future | 通用 future | 取决于具体异步任务 |
| Editor SignalMailbox | 不等待；按 id 读取结果 | 不阻塞；页面侧处理超时/失败 JSON |

## 8. 直接共享状态（不走消息机制）

这些不是命令/快照/事件通道，但属于实际的跨线程协作面。

### SharedDataHub

- 公共 API 已在类头按 Snapshot 读模型、写入收件箱、直接共享叶子状态/租约三组标注；图像写租约表已提取为私有 `ImageLeaseTable`（02adeb3b），相机/变换/几何快照存储已提取为私有 `CameraSnapshotStore`（68f83d29）、`TransformSnapshotStore`（32e99609）、`GeometrySceneSnapshotStore`（97daf396），变换/相机 inbox 已分别提取为 `TransformInbox`（98607e4b）和 `CameraInbox`（5e855549），actor metadata/default surface/viewport UI state 已提取为 `SharedLeafState`（c9a96adb）；对外 API 不变，剩余 registry-backed helpers 和公开 `skinned_output_mutex`。
- `actor_guids_`：`actor_metadata_mutex_` 保护；
- `image_locks_`：按句柄分锁的 `shared_mutex` 和图像读写租约；
- `skinned_output_mutex`：蒙皮输出缓冲的共享读写；
- `default_surface_`：默认 surface 的标量值和版本号，由 mutex 保护；
- `pending_camera_state_updates_`：mutex 保护的待处理相机状态 map；
- `requested_camera_vision_`：按相机/setting 保存的请求值和 sequence；
- `viewport_ui_states_`：mutex 保护的视口 UI 状态；
- `camera_snapshot_` 的 `seed_camera_snapshot` / `remove_camera_snapshot_row`：快照写入入口；当前由结构命令 owner 路径完成初始 seed，调用方仍必须是 owner。

### NetworkSystem

- `pending_mutex` 保护多组待处理 Actor/场景/文件传输/同步数据队列；
- [NetworkIdentityRegistry](<../src/systems/network/network_identity.h>) 内部的 mutex 保护身份映射；身份句柄/序号在 sync boundary 的 owner 侧构建，网络线程只写入构建结果；
- `LWWState` 内部的 mutex 保护同步版本状态；
- 网络线程和 UI/编辑器线程通过这些队列、锁和 SyncBoundary 交叉通信。

### 其他协调状态

- `Editor::SignalMailbox` 自身的 mutex、pending 队列和结果表；
- `PythonRuntimeCoordinator` 的状态原子量、队列和 ticket 状态；
- `SurfaceFrameGate`、`UiSurfaceLifecycle` 的 mutex/condition_variable 和 ticket 状态；
- 引擎/系统生命周期与统计：EngineRuntime 的 `initialized_`/`running_`/`exit_requested_`、SystemBase 的 state/fps、Display 的 frame submission/device lost、GPU 内存计数、ResourceCache 的状态/引用计数等；
- ThreadPool 的队列、worker 状态和 future。

## 9. 当前实现中的例外和风险点

1. **请求/应答实现重复**：`CommandTicket` 保留 owner-bound 票据，截图请求也已迁入；`PythonRuntimeTicket` 与 `SurfaceCompletionTicket` 的一次性完成状态已共用 `Kernel::CompletionSlot`，但仍分别决定超时/取消/结果语义；surface removal 已去掉 promise 双路径；其他 `promise/future` 仍按各自边界保留。
2. **快照 + pending 的读己之写不统一**：相机、变换、力学、光学、声学、环境提供 `*_view()` 叠加 pending 的读法；网络状态只是普通快照，其他状态是否允许 pending view 没有统一规则。
3. **同名不同义**：`OpticsFrameCommandChannel`/`UIFrameCommandChannel` 实际是帧所有权交接，不是配置命令；`SyncBoundaryChannel` 同时有阻塞等待请求和非阻塞写入（其中身份构建也使用请求路径）。
4. **SharedDataHub 责任过重**：仍在门面层保留 registry-backed helpers 和公开 `skinned_output_mutex`；快照、inbox、图像租约和叶子状态已提取为私有组件，命令缓冲与待处理 map 两种机制并存。
5. **EventStream 使用面不均衡**：事件基础设施存在，但当前主要承接关闭事件；编辑器异步信号使用独立的 `SignalMailbox`。

已修复记录：

- `CameraSnapshot` 初始 seed 已移到结构命令 owner 路径（b996bada）；SDK 不再从创建线程直接发布快照。
- `NetworkIdentityRegistry::register_actor()` 的组件读取已移到 sync boundary 的 owner 侧，网络线程只写注册表（fffffbe5）。
- 运行时通信对象的静态所有权迁移完成：5 个命令通道、`SignalMailbox`、输入事件队列、`ThreadPool`、`SyncBoundaryChannel` 由运行时拥有；静态实例仅保留为无上下文回退（2ea6d0f9、50fbceec、3b5c1eac、390fc85e、49b6dd3e、cc0a94ff）。
- 仓库内无生产者的网络控制命令层已删除：`NetworkCommand`、`NetworkCommandChannel`、`NetworkReplyQueue`（8eb89f8c）；无读者的 `NetworkStateChannel` 也已删除（9555b2e1）；`NetworkSystem` 的原生调用契约保留。
- 删除 `SharedDataHub::set_pinned` 和 `NetworkIdentityRegistry` 已失效的 `SharedDataHub` 依赖（aa9648d0）。
- `PythonRuntimeTicket` 与 `SurfaceCompletionTicket` 的一次性完成/等待机制合并为 `Kernel::CompletionSlot`，公开语义不变（ec52cfd5）。
- surface removal 的 `DisplaySurfaceCommand::done` promise 路径与 `SurfaceLifecycleAcks` promise 列表删除，统一使用 `SurfaceCompletionTicket`（23b179fa）。
- 截图请求迁移到 `CommandTicket`，删除 `std::promise<bool>`/`shared_future<bool>` 路径；SDK request/state API 不变（e7521783）。

## 10. 维护指南

后续新增或修改跨线程通信时，先更新本清单中的对应行，并确认以下几点：

1. 状态属于哪个线程，所有者是谁；
2. 写入口是命令、拥有者任务、回调还是直接共享状态；
3. 读入口是快照、pending view、事件还是请求/应答；
4. 等待是否有 timeout、无进展预算、取消和停机结算；
5. 生命周期是 `RuntimeContext` 拥有还是进程静态；
6. 这是命令、快照、事件、请求/应答还是纯同步原语，不要用 `Channel` 混称。

快速盘点命令：

```text
rg "Kernel::CommandBuffer<" src
rg "class .*Channel" src
rg "SnapshotChannel<" src
rg "get_stream<|EventStream<" src
rg "SignalMailbox|PythonRuntimeCoordinator" src
rg "add_tick_boundary_task|set_dag_lifecycle_hooks|set_tick_boundary_hook" src
```
