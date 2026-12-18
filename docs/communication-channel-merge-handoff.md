# CoronaEngine 通道与跨线程入口清单

> 用途：交给分析者评估哪些通道可以统合，以及如何统合。
> 范围：当前 `feat/scene-command-pipeline` 工作区。
> 约定：只列类和入口，不列具体方法；除非另有说明，所有入口都要求保留现有行为、顺序和性能特征。

## 0. 摘要

- `Kernel::CommandBuffer` 命令通道类：13 个。
- 按底层 `CommandBuffer` 实例计：15 个（`AcousticsCommandChannel` 一个类内部包含 3 个队列）。
- `EngineRuntime` 注册 13 个通道类；`SceneRuntime` 注册其中 9 个（8 个场景/领域通道 + 截图通道）。
- 只读快照通道：7 个。
- 复合边界：`SyncBoundaryChannel`。
- 另有编辑器邮箱、Python 请求队列、脚本输入队列、CEF 主线程任务、网络数据面队列、线程池和事件流等入口。
- 本轮已无“生产端和消费端都不存在”的顶层通道；之前的 `NetworkCommandChannel`、`NetworkReplyQueue`、`NetworkStateChannel` 已删除。

## 1. `CommandBuffer` 命令通道

所有类都是跨线程、单消费者队列。`Engine` 表示注册于 `EngineRuntime`，`Scene` 表示注册于 `SceneRuntime`。

| # | 通道类 | 策略 | 运行时 | 消费方 | 主要职责 |
|---|---|---|---|---|---|
| 1 | `StructuralCommandChannel` | FIFO | Engine + Scene | `SceneCommandPipeline` 第 1 阶段 | ECS 创建/销毁、结构关系、owner-bound 完成 |
| 2 | `SceneCommandChannel` | FIFO | Engine + Scene | `SceneCommandPipeline` 第 2 阶段 | 场景成员、活动相机、场景环境 |
| 3 | `MechanicsStructuralChannel` | FIFO | Engine + Scene | `SceneCommandPipeline` 第 3 阶段 | Mechanics 回调绑定 |
| 4 | `EnvironmentCommandChannel` | LatestWins | Engine + Scene | `SceneCommandPipeline` 第 4 阶段 | 环境参数 |
| 5 | `GeometryCommandChannel` | FIFO | Engine + Scene | `GeometrySystem` | 几何、IK、节点 override |
| 6 | `MechanicsCommandChannel` | LatestWins | Engine + Scene | `MechanicsSystem` | 刚体、质量、阻尼、约束状态 |
| 7 | `OpticsCommandChannel` | LatestWins | Engine + Scene | `OpticsSystem` | 可见性、材质、Optics 状态 |
| 8 | `AcousticsCommandChannel` | 混合 | Engine + Scene | `AcousticsSystem` | 状态更新，以及独立的播放/停止 FIFO |
| 9 | `OpticsScreenshotCommandChannel` | FIFO | Engine + Scene | `OpticsSystem` | 截图请求与完成票据 |
| 10 | `OpticsFrameCommandChannel` | LatestWins（按 surface） | Engine | `DisplaySystem` | Optics 帧交接 |
| 11 | `UIFrameCommandChannel` | LatestWins（按 surface） | Engine | `DisplaySystem` | UI 帧交接与 first-present ticket |
| 12 | `DisplaySurfaceCommandChannel` | FIFO | Engine | `DisplaySystem` | surface 注册/移除与生命周期 ticket |
| 13 | `UiCommandChannel` | FIFO | Engine | `UiSystem`（主线程） | UI 窗口请求 |

消费分组：

```text
SceneCommandPipeline: Structural -> Scene -> MechanicsStructural -> Environment
GeometrySystem:       Geometry
MechanicsSystem:      Mechanics
OpticsSystem:         Optics + OpticsScreenshot
AcousticsSystem:      AcousticsUpdate + AcousticsPlay + AcousticsStop
DisplaySystem:        DisplaySurface + OpticsFrame + UIFrame
UiSystem:             UiCommand
```

补充：

- `AcousticsCommandChannel` 不是单一队列，内部有 3 个 `CommandBuffer`。
- `SceneCommandPipeline` 的四阶段顺序是语义要求，不是实现细节。
- `DisplaySystem` 的处理顺序是 surface 命令先于帧命令，Optics 帧先于 UI 帧；surface 命令还必须在任何提前返回之前处理。
- 每个 `CommandBuffer` 默认容量为 4096，使用一把互斥锁保护；按命令类型分别拥有 key、合并策略和 merge 规则。

## 2. 只读快照通道

使用 `Kernel::SnapshotChannel<T>` 的状态投影：

| 快照状态 | 所在对象 |
|---|---|
| CameraSnapshot | `SharedDataHub::CameraSnapshotStore` |
| TransformSnapshot | `SharedDataHub::TransformSnapshotStore` |
| GeometrySceneSnapshot | `SharedDataHub::GeometrySceneSnapshotStore` |
| MechanicsSnapshot | `MechanicsCommandChannel` |
| OpticsSnapshot | `OpticsCommandChannel` |
| EnvironmentSnapshot | `EnvironmentCommandChannel` |
| AcousticsSnapshot | `AcousticsCommandChannel` |

它们都是只读快照，不是写命令队列，没有生产者/消费者之间的“完成”语义。

## 3. 复合边界、生命周期和完成对象

不是普通 `CommandBuffer`，但属于跨线程通信对象：

- `SyncBoundaryChannel`：Network 线程与 DAG 线程之间的复合边界，包含出站帧请求、身份构建请求和入站远端写入。
- `Kernel::CommandBoundary`：owner 存活、tick 边界相关状态对象。
- `SceneCommandPipeline`：四阶段场景命令的消费/诊断协调。
- `SurfaceFrameGate` / `SurfaceFrameCoordinator`：Display 帧租约与回收协调。
- `ForwardCompletionFence` / `SurfaceLifecycleAcks`：Display 生命周期关闭与完成线性化。
- `SurfaceCompletionTicket` / `UiSurfaceLifecycle`：surface 注册、首次上屏和移除完成语义。
- 完成原语：`Kernel::CommandTicket`、`Kernel::CompletionSlot<T>`、`PythonRuntimeTicket`、`SurfaceCompletionTicket`。

## 4. 其他邮箱、队列和跨线程入口

| 入口 | 归属/方向 | 职责 |
|---|---|---|
| `Editor::SignalMailbox` | EngineRuntime；编辑器线程 → Python runtime | 编辑器信号请求与结果 |
| `PythonRuntimeCoordinator` / `PythonRuntimeTicket` | Python runtime | Python 请求、取消、超时和响应 |
| `InputEventQueue`（内部类） | EngineRuntime；UI/输入线程 → Python runtime | 脚本输入事件 |
| `BrowserManager` | CEF/主线程 | CEF 主线程任务入口 |
| `NetworkSystem` 内部 pending 队列 | NetworkSystem/网络线程与 UI/编辑器线程 | Actor 创建、变换、删除、状态、场景快照、文件传输、全量同步待处理数据 |
| `ThreadPool` / `TaskGroup` | EngineRuntime/SceneRuntime 拥有 | 通用工作线程任务入口 |
| `EventStream<T>` / `IEventStreamRegistry` | KernelContext | 事件发布/订阅 |
| `SharedDataHub::TransformInbox` | SharedDataHub 内部私有组件 | 变换 pending inbox |
| `SharedDataHub::CameraInbox` | SharedDataHub 内部私有组件 | 相机 pending inbox |
| `SharedDataHub::SharedLeafState` | SharedDataHub 内部私有组件 | actor metadata、default surface、viewport UI 等叶子状态 |
| `SharedDataHub::ImageLeaseTable` | SharedDataHub 内部私有组件 | 图像写租约锁表 |

直接共享状态/线程安全注册表（不是入口队列）：

- `NetworkIdentityRegistry`
- `LwwState`
- `NetworkSystem` 数据面 pending 数据
- 各系统自己的互斥量、原子量和统计状态

## 5. 当前为什么无法直接合并/统合

### 5.1 队列策略不同

`CommandBuffer` 的一个实例只有一个命令类型和一套策略：

- `Structural`、`Scene`、`MechanicsStructural`、`Geometry`、`Screenshot`、`DisplaySurface`、`UiCommand` 是 FIFO；
- `Environment`、`Mechanics`、`Optics`、`OpticsFrame`、`UIFrame` 是 LatestWins；
- `Acoustics` 本身已经采用“多个独立列表组合”的方式。

把不同策略的命令塞进一个 `CommandBuffer` 会改变合并、丢弃或顺序语义。若使用变体命令，就需要在一个命令类型里实现按种类区分的合并规则，复杂度会上升。

### 5.2 消费线程、消费阶段或消费系统不同

- `Structural/Scene/MechanicsStructural/Environment` 在同一个 DAG tick 边界但必须按固定四阶段顺序消费。
- `Geometry/Mechanics/Optics/Acoustics` 由不同系统在自己的更新阶段消费。
- `UiCommand` 由主线程的 `UiSystem` 消费。
- `DisplaySurface/OpticsFrame/UIFrame` 由 Display 线程消费。
- 如果实际队列合并，原本互相独立的消费阶段会变成按生产者入队顺序交错处理，改变 tick 内时序。

### 5.3 存在严格的先后依赖

- surface 注册/移除命令必须早于帧命令，并且必须在 Display 的任何提前返回之前处理；这是为等待回执的调用方保证不超时的路径。
- `SceneCommandPipeline` 的四阶段有固定顺序。
- Display 当前先消费 Optics 帧，再消费 UI 帧。
- 这些顺序不能仅靠“合并到一个队列”自然保留。

### 5.4 合并 key 和 merge 规则不同

- 状态命令按实体/相机/环境等 key 合并。
- 帧命令按 surface 合并。
- `UIFrameCommand` 还有特殊的 first-present ticket 保留规则；`OpticsFrameCommand` 没有同样的规则。
- 一个统一 key 无法表达这些区别；使用组合 key 则会影响去重、容量、淘汰和读取 pending 视图的语义。

### 5.5 EngineRuntime 与 SceneRuntime 是同类型、不同实例

`EngineRuntime` 和 `SceneRuntime` 注册相同类型的通道，不代表有重复的对象可以合并。这两个 runtime 各自拥有独立实例，这是多 runtime/多场景隔离和生命周期管理的基础；跨 runtime 共享会改变上下文解析和隔离语义。

### 5.6 完成/回执语义不能简单统一

- `CommandTicket` 面向 owner-bound 操作，有应用、放弃、等待切片、停机/无进展结算等语义。
- `CompletionSlot<T>` 只负责一次性完成值，Python runtime 和 surface ticket 各自保留超时、取消、结果类型语义。
- `SurfaceCompletionTicket` 绑定 surface 生命周期结果。
- `PythonRuntimeTicket` 绑定 Python runtime 响应和取消。
- `Editor::SignalMailbox`、脚本输入队列和网络 pending 队列又各自有不同的线程模型和结果协议。

把它们合并成一个通用“请求/回执”类型会需要统一结果模型、超时策略、取消语义和停机结算规则，风险高于收益。

### 5.7 快照/共享状态不是命令队列

快照只读、没有完成回执；`SharedDataHub` 内部 inbox、`NetworkSystem` pending 队列、`LwwState` 等有各自的锁、key 和读写模型。它们不是单纯的多余通道，合并会改变领域状态的读写边界面。

### 5.8 性能与容量约束

实际合并队列可能带来：

- 不同生产者共享同一把 push 锁，增加跨线程竞争；
- 变体命令以最大负载大小存储，增加每条命令的内存占用和缓存压力；
- 一个队列只有一个容量（默认 4096），两条队列合并后若不增加容量就会降低总缓冲能力；
- 去重 key 合并后可能错误覆盖不同种类的命令；
- 消费者一次处理更多种类的命令，延迟分布发生变化。

当前没有针对这些合并方案的 benchmark 或顺序回归测试，因此不能直接断言“无性能影响”。

### 5.9 类型本身就是运行时边界和 API

通道类通过 `RuntimeContext` 解析和拥有，同时被生产者、消费者、测试和静态守卫引用。删掉一个类型或改变注册归属，会改变装配和 API，而不只是整理队列实现。

## 6. 分组的可行性判断

| 分组 | 结论 | 原因 |
|---|---|---|
| `OpticsCommandChannel` + `OpticsScreenshotCommandChannel` | 可做容器级归并；不建议实际共用同一队列 | 同一 owner/consumer，分别是 LatestWins 与 FIFO，截图还带 `CommandTicket` |
| `OpticsFrameCommandChannel` + `UIFrameCommandChannel` | 理论上可合成带 kind 的帧队列，但需要专门验证 | 同 consumer、同策略、按 surface；但负载类型、UI merge 规则、容量和两个生产者的锁竞争都需设计 |
| `DisplaySurfaceCommandChannel` + 帧通道 | 不可直接合并 | surface 必须先于帧，且在提前返回前处理；FIFO 与生命周期 ticket 语义不同 |
| `Structural/Scene/MechanicsStructural/Environment` | 不建议真实合并 | 固定四阶段顺序，FIFO/LatestWins 混合 |
| `Geometry/Mechanics/Optics/Acoustics` | 不建议真实合并 | 不同系统/更新阶段/pending view 语义 |
| `Acoustics` 内部播放/停止 FIFO | 不建议合并 | 当前处理顺序为全部播放后全部停止；按真实入队顺序合并会改变行为 |
| `UiCommand` 与 UI 帧/Display 通道 | 不可合并 | 主线程 vs Display 线程/消费方 |
| `SyncBoundaryChannel` 与普通通道 | 不可简单合并 | 出站/身份请求、入站远端写入各有等待和合并规则 |
| 7 个 SnapshotChannel | 不可当作命令队列合并 | 只读、无完成语义，读模型不同 |
| `SharedDataHub` 内部 inbox / 其他 pending 队列 | 不建议合并进通用通道 | 私有锁、pending view 和领域数据协议不同 |
| EngineRuntime / SceneRuntime 同名通道 | 不应共享实例 | 两个 runtime 的独立生命周期与上下文隔离 |
| `ThreadPool` / 资源 future / 各类内部 future | 不应并入命令票据体系 | 通用异步任务语义，不是 owner-bound 命令完成 |

## 7. 若目标是减少“通道数量”，当前最安全的候选

仅做**容器级归并**，保留原队列、锁、策略和消费顺序：

1. 将 `OpticsScreenshotCommandChannel` 并入 `OpticsCommandChannel` 的所有权容器，内部仍保留独立截图 FIFO。
2. 将 `DisplaySurfaceCommandChannel`、`OpticsFrameCommandChannel`、`UIFrameCommandChannel` 并入一个 Display 通道容器，内部保留三条独立队列，处理顺序不变。
3. 可将 `SceneCommandChannel`、`MechanicsStructuralChannel`、`EnvironmentCommandChannel` 归入一个 Scene 阶段容器；`StructuralCommandChannel` 由于被更广泛的调用方使用，建议单独保留。

这些方案不会减少底层 `CommandBuffer`、互斥锁或实际队列数量，只减少运行时注册项和通道类型数量。

## 8. 交给分析者的关键问题

1. 目标是减少 `CommandBuffer`/锁数量，还是只减少 `RuntimeContext` 注册的通道类型数量？
2. 是否允许引入带 kind/变体的统一命令，代价是每类命令的 merge/key/capacity/锁语义重新设计？
3. 是否能把“同一 owner/consumer 的多个队列”定义成一个 owner inbox 容器，同时保持内部独立队列和顺序？这算不算可接受的统合？
4. 帧交接的两个队列是否值得真正合并？需要哪些行为、顺序和性能回归测试？
5. `CommandTicket`、`CompletionSlot<T>`、`PythonRuntimeTicket`、`SurfaceCompletionTicket` 是否应保持类型分离，只共享底层原语？如何在不增加抽象层的前提下统一？
6. 多 runtime（Engine/Scene）是否必须保持实例隔离？如果共享，生命周期和场景隔离如何保证？
7. 网络数据面、快照和 SharedDataHub pending inbox 是否明确排除在“命令通道统合”之外？
8. 有哪些公开 API、SDK、编辑器或测试契约不能改变？
9. 合并后的验收标准是什么：通道类型数量、实际队列数量、锁数量、内存、延迟、顺序一致性，还是仅代码结构？
10. 是否需要先建立基准和顺序回归测试，再评估任何真实队列合并？

## 9. 已删除或不在当前清单中的旧通道

- `NetworkCommandChannel`
- `NetworkReplyQueue`
- `NetworkStateChannel`
