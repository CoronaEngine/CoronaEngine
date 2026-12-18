# CoronaEngine 跨线程通信整体优化方案

- 状态：已确认；Phase 1、Phase 2、路线 2 静态所有权迁移已完成；路线 3 的 SharedDataHub 物理拆分已开始，旧票据适配器开始清理（b996bada、8332fa50、fffffbe5、2a83d453、2ea6d0f9、50fbceec、3b5c1eac、390fc85e、49b6dd3e、cc0a94ff、02adeb3b、68f83d29、32e99609、97daf396、98607e4b、5e855549、c9a96adb、3b836679、8eb89f8c、aa9648d0、ec52cfd5、9555b2e1、23b179fa、e7521783）
- 日期：2026-12-17
- 代码基线：`feat/scene-command-pipeline` @ `1e395bbe`
- 当前盘点：[communication-inventory.md](<communication-inventory.md>)
- 采用路线：**路线 1：概念与规则收口 + 低风险清理**

## 1. 决策摘要

这轮不把现有命令通道合并成一个总线，也不新增统一通信框架。先解决真正造成混乱的四件事：

1. 区分**传输形态**和**完成语义**：命令、快照、事件、拥有者任务、帧交接、邮箱是传输；票据/等待策略是完成语义，不是另一条队列。
2. 每条通信路径明确**所有者、生产者、消费者和生命周期**。
3. 统一**等待、取消、停机结算**的规则，但不强行统一所有现有实现。
4. 把现有实现归入规则；只有明确违反契约且低风险的点才进入后续修复。

路线 2（把静态通道迁入运行时）和路线 3（统一通信基础设施）不属于最初的路线 1 批次；路线 2 的命令通道第一步已另行实施。

## 2. 目标与非目标

### 2.1 目标

- 给出一个能长期使用的通信分类，而不是继续按文件名和 `Channel` 后缀猜语义。
- 让“状态归谁所有、怎么读、怎么写、怎么等待”有明确答案。
- 为后续代码审查提供统一检查表。
- 在不改变外部 API 和主要行为的前提下，减少概念混用和同类机制的重复。
- 不增加新线程、不增加通用命令总线、不制造新框架。

### 2.2 非目标

- 不合并物理命令队列。
- 不重命名全部现有 `*Channel` 类型。
- 路线 1 期间不把当时的 6 个静态命令通道迁入 `RuntimeContext`；该迁移已在路线 2 第一步单独完成。
- 不拆分 `SharedDataHub` 的物理类；只先把它包含的状态类型讲清楚。
- 不替换 Python/CEF 的编辑器通信，不改网络协议。
- 不重做性能，也不改变现有 DAG 调度和 tick 顺序。

## 3. 当前问题归纳

盘点中看到的主要问题不是“命令通道有 13 个”，而是下面几类东西混在了一起：

| 混在一起的东西 | 当前表现 |
|---|---|
| 传输形态 | 命令队列、快照、事件、拥有者任务、帧交接、编辑器邮箱、直接 mutex 共享状态 |
| 完成语义 | fire-and-forget、`CommandTicket`、`PythonRuntimeTicket`、`SurfaceCompletionTicket`、promise、future、事件订阅 |
| 等待策略 | 无等待、DAG 无进展预算、固定 150ms、deadline、无 deadline、通用 future |
| 所有权 | `RuntimeContext` 拥有、系统静态单例、进程静态邮箱、线程池、脚本运行时 |
| 读写模型 | 只读快照、快照 + pending 的 view、命令 peek、mutex 保护的 map、直接 seed |
| 名称 | 帧交接、请求、快照、同步边界都叫 `Channel` 或和 `Channel` 放在一起 |

最需要避免的误解是：**“带返回值”不等于“需要另一套队列”，“没有 State 变更”也不等于“命令”。**

## 4. 目标模型

### 4.1 前提：状态只有一个所有者

每个可变的领域状态都有一个所有者线程：

- ECS 领域状态：DAG 线程；
- UI/窗口/SDL/CEF 状态：主线程；
- Python runtime 状态：Script 线程；
- NetworkSystem 网络状态：Network 线程；
- 通用异步计算结果：`ThreadPool` 的工作线程产生，结果通过 future 或所有者边界回到调用方。

只有所有者线程能直接修改变更中的状态。其他线程的写入必须通过下一节定义的传输形态之一；读取只能通过快照或明确的请求结果。

### 4.2 传输形态

#### A. Command / Inbox（命令 / 收件箱）

- **用途**：要求所有者线程修改它拥有的状态。
- **方向**：任意生产者 → 拥有者线程。
- **消费点**：拥有者的 `update()` 或 tick 边界。
- **策略**：FIFO 或 LatestWins；按字段合并时必须显式实现 `merge`。
- **完成**：默认 fire-and-forget；需要结果时使用票据。票据不是另一条命令队列。
- **当前例子**：`StructuralCommandChannel`、`SceneCommandChannel`、`GeometryCommandChannel`、`MechanicsCommandChannel`、`OpticsCommandChannel`、`AcousticsCommandChannel`、`EnvironmentCommandChannel`、`DisplaySurfaceCommandChannel`、`UiCommandChannel` 等。

#### B. Snapshot（只读快照）

- **用途**：对外提供某个完整 tick 的不可变读模型。
- **方向**：拥有者发布 → 任意线程读取。
- **策略**：没有队列、没有回执、没有等待、没有丢失语义；读者拿当前 revision。
- **完成**：无。需要“请求后拿到新状态”时，用 Command + 票据，或 Mailbox。
- **当前例子**：Camera、Transform、GeometryScene、Mechanics、Optics、Environment、Acoustics 共 7 个 `SnapshotChannel`。

#### C. Event（事件）

- **用途**：广播“已经发生的事实”。
- **方向**：发布者 → 多个订阅者。
- **约束**：不承担状态变更，不要求订阅者写入；不能作为命令队列使用。
- **当前例子**：`EventStream`，当前主要用于 `EngineShutdownEvent`。编辑器页面信号不是 Event，见 Mailbox。

#### D. Owner Task（拥有者任务）

- **用途**：在指定拥有者线程上执行延迟工作或注册回调。
- **方向**：装配/注册方 → 拥有者线程。
- **约束**：任务必须在拥有者边界执行，且注册的生命周期必须绑定到拥有者；不能把任意跨线程回调当通用消息。
- **当前例子**：tick boundary hook、`add_tick_boundary_task`、DAG start/stop hook；`MechanicsStructuralChannel` 是“注册回调的命令”，回调本身在 DAG 线程执行；`BrowserManager` 的主线程任务队列也属于这一类。

#### E. Handoff / Lease（帧或资源交接）

- **用途**：把一帧、图像或资源所有权交给另一个消费者。
- **方向**：生产者 → 唯一消费者。
- **特征**：通常是 LatestWins，消费者拿 lease/所有权，不做“修改 owner 状态”的语义。
- **完成**：不把回收执当作普通命令完成；surface 注册/移除这种生命周期操作仍可作为 Command + 生命周期 ticket。
- **当前例子**：`OpticsFrameCommandChannel`、`UIFrameCommandChannel`；surface 的租约和销毁协调属于这一类/生命周期同步。

#### F. Mailbox / RPC（外部邮箱）

- **用途**：跨语言、跨执行环境或编辑器页面的请求/应答。
- **特征**：带序列化、请求 id、结果关联和外部超时；与引擎内部命令总线分开。
- **当前例子**：`Editor::SignalMailbox`、`PythonRuntimeCoordinator`；输入事件队列是从 UI 到 Python 的单向邮箱。
- **约束**：不能因为已经有邮箱，就把所有引擎命令都接进去；也不能让引擎命令直接依赖邮箱的线程模型。

#### G. Direct Shared State（直接共享状态）

- **允许的情况**：生命周期很短的叶子值、计数器、标志、租约、锁，且不会承载复杂状态机。
- **不允许的情况**：把整个领域状态通过 mutex/公开字段跨线程共享；这会绕过所有者和快照规则。
- **当前例子**：`SharedDataHub` 的 actor GUID、image lock、default surface、viewport UI state、pending camera state map；NetworkSystem 的 `pending_mutex` 数据和身份映射；系统生命周期/统计原子量。

### 4.3 完成语义是独立的一层

在目标模型中，**Request/Response 不是一种新的传输队列**：

- 进程内、拥有者线程完成的操作：`Command` + 完成票据（当前复用 `CommandTicket` / `StructuralRequest`）；
- 跨语言、外部或带异步执行环境的调用：`Mailbox` + 该边界的票据/回执；
- 不等待：无票据；
- 只读：Snapshot，或带票据的请求。

现有等待实现先不强行替换：

| 现有实现 | 定位 | 本轮策略 |
|---|---|---|
| `CommandTicket` / `StructuralRequest` | 拥有者线程命令完成 | 继续作为进程内命令票据；同步/异步入口共用 |
| `PythonRuntimeTicket` | 跨语言 Python 调用 | 保留为 Python runtime mailbox 适配器；完成状态与 Surface 共用 `Kernel::CompletionSlot` |
| `SurfaceCompletionTicket` | surface 生命周期应答 | 保留为资源生命周期协议；完成状态与 Python 共用 `Kernel::CompletionSlot`；移除路径已去掉 promise |
| `CommandTicket` 截图 | 截图请求应答 | 已迁移到 owner-bound 完成票据（e7521783），SDK request/state API 不变 |
| `std::future` | 线程池/资源任务 | 保留为通用异步任务，不纳入命令通道 |
| `EventStream` 订阅等待 | 事件消费 | 保留为事件语义，不作为命令完成 |

规则是：**新代码不能在没有说明的情况下再造一套 promise/reply queue；先证明现有票据或现有 mailbox 适配器不适用。**

### 4.4 等待策略

只保留三种明确类别：

1. **拥有者边界等待（DAG liveness）**
   - 适用于必须等所有者线程应用的操作，例如结构命令创建、同步帧请求。
   - 使用无进展预算和心跳，不用短墙钟超时；DAG 停止或闩锁时失败。
   - 现有默认 10s、最大 120s 作为当前配置记录；以后可以调整数值，但不改变语义。

2. **外部 deadline 等待**
   - 适用于网络回复、Python runtime、surface 注册/移除、截图等非 tick 边界的调用。
   - 调用方或协议给出明确 deadline；超时后清理迟到回复，不能让结果表无限增长。
   - 现有 150ms 网络等待、Surface ticket deadline、Python ticket timeout 保留现状。

3. **不等待**
   - 适用于 fire-and-forget 命令、事件、帧交接、拥有者任务。
   - 失败只能通过日志、诊断计数或下一次读模型体现；不得偷偷变成阻塞调用。

**禁止**：给已在 DAG 排队、尚未处理的命令再加一个短墙钟超时；这会把慢 tick 误判成卡死。

### 4.5 命名和分类规则

本轮不改现有类型名，避免无谓的 API churn。文档、注释和审查应采用语义名称：

| 语义类别 | 当前类型/能力 | 未来命名方向 |
|---|---|---|
| Command / Inbox | 现有 `*CommandChannel`、`MechanicsStructuralChannel`、`SharedDataHub` 内部命令缓冲 | `CommandInbox`/`CommandQueue` 的语义；不再为普通请求单独造 `*Channel` |
| Snapshot | `SnapshotChannel` | `Snapshot`/`SnapshotStore` |
| Event | `EventStream` | `EventBus`/`EventStream` |
| Owner Task | tick boundary task、DAG hooks | `OwnerTask`/`BoundaryTask` |
| Handoff | `OpticsFrameCommandChannel`、`UIFrameCommandChannel` | 帧交接/lease inbox，不按普通命令理解 |
| Mailbox | `SignalMailbox`、`PythonRuntimeCoordinator`、网络回执 | `Mailbox`/`Rpc` |
| Lifecycle State | `CommandBoundary` | 共享生命周期状态，不是通道 |

明确要求：

- 新代码不要因为“需要返回值”就新增一条请求队列；优先复用 Command + ticket 或 Mailbox。
- 不要因为“名字里有 Channel”就把它当命令；帧交接、快照、同步边界要按语义分类。
- `CommandBoundary` 是生命周期状态；与 Command 无关。
- `SyncBoundaryChannel` 目前同时包含“出站帧请求”和“入站远端写入”两个语义；所有权已迁移，语义拆分仍留给路线 3。

### 4.6 选择规则（决策树）

```text
要修改某个状态？
  是 -> 该状态的所有者是谁？
          是 DAG/系统线程 -> Command inbox（需要回应再加 ticket）
          是主线程/Python/Network 线程 -> 对应 owner inbox
  否 -> 要读状态？
          是 -> Snapshot；需要保证最新结果才用 Command + ticket / Mailbox
          否 -> 要通知过去发生的事？
                  是 -> Event
                  否 -> 要转移帧/资源所有权？
                          是 -> Handoff/Lease
                          否 -> 要跨语言/跨执行环境调用？
                                  是 -> Mailbox
                                  否 -> 要延迟到拥有者线程执行？
                                          是 -> Owner Task
                                          否 -> 只为叶子值/标志/租约使用同步原语
```

## 5. 现有清单的语义归类

物理上仍是盘点中的那些类型；下面只是把语义分层。

| 语义类别 | 当前内容 |
|---|---|
| Command / Inbox | 13 个 `CommandBuffer` 通道中，除两个帧交接以外的 11 个命令型通道；`SharedDataHub` 的 Transform/Camera 命令缓冲；`SyncBoundaryChannel` 的入站写入部分 |
| Handoff / Lease | `OpticsFrameCommandChannel`、`UIFrameCommandChannel`；surface 的租约/销毁协调 |
| Snapshot | 7 个 `SnapshotChannel` |
| Event | `EventStream`；当前主要承接 `EngineShutdownEvent` |
| Owner Task | tick boundary hook、`add_tick_boundary_task`、DAG start/stop hooks；Mechanics 回调注册；`BrowserManager` 主线程任务 |
| Mailbox / RPC | `SignalMailbox`、`PythonRuntimeCoordinator`、输入事件队列；NetworkSystem 的待处理队列是内部数据面队列，不对外当 Channel 暴露 |
| 直接共享状态 | `SharedDataHub` 的 map/标量/锁、NetworkIdentityRegistry、LWWState、NetworkSystem `pending_mutex`、生命周期/统计原子量、SurfaceFrameGate 等 |
| 混合形态（保留，但标注） | `SyncBoundaryChannel` 同时有同步帧请求和异步远端写入；`SharedDataHub` 同时承担快照、命令和直接共享状态 |

按语义看，原来的 **13 个 CommandBuffer 通道** 可以理解为：

- **11 个命令型通道**；
- **2 个帧交接通道**。

这不需要现在改类名，但后续新增代码不应把帧交接继续当普通命令实现。

## 6. 规则（落地后用于代码审查）

1. **单所有者**：可变的领域状态只有一个所有者线程；其他线程不能直接写。
2. **写必走 inbox**：跨线程写入必须走 Command / Mailbox 等明确机制；不能通过快照、事件或裸共享状态写 owner 状态。
3. **读必走快照或结果**：跨线程读取使用 Snapshot，或等待明确的 Command/Mailbox 结果；不能读取未受保护的 owner 对象或字段。
4. **快照单发布者**：Snapshot 的发布者必须是 owner；不得从创建/编辑线程直接 seed 快照。已知 `CameraSnapshot` seed 是待修复例外。
5. **完成必有一个票据**：一个需要等待的操作只能有一个结算点；owner 只应用一次，等待方可以等待或 abandon，DAG 停止时全部结算，不能悬空。
6. **等待策略不混用**：DAG 拥有者操作使用 liveness/no-progress；外部调用使用 deadline；fire-and-forget 不等待。
7. **事件只描述事实**：Event 不能修改状态，不能替代命令，不能要求订阅者必须有结果。
8. **拥有者任务不是通用回调**：跨线程回调和延迟任务只能通过拥有者任务/边界入口注册，不能随意保存外部线程的 `std::function` 后异步调用。
9. **静态对象必须显式声明**：只有进程级、无运行时隔离需求的对象才可以使用静态单例；运行时可变状态必须由 `RuntimeContext` 拥有。新增运行时静态通道必须作为例外审批并写入清单。
10. **SharedDataHub 按职责使用**：快照、命令缓冲、直接共享状态分别登记；不要继续把新的通信机制塞进它。
11. **新代码不造第二套基础层**：优先复用现有 `CommandBuffer`、`SnapshotChannel`、`CommandTicket`、`EventStream`、`SignalMailbox` 等；新增通用类型前必须先更新本方案和盘点。
12. **保持边界**：不新增常驻线程；不把网络协议、CEF 桥接或外部 SDK API 卷进这轮规则收口。

## 7. 例外清单与后续处理

| 例外 | 当前问题 | 本轮处理 | 后续方向 |
|---|---|---|---|
| CameraSnapshot seed | 已修复（b996bada）：初始快照由结构命令 owner 路径播种；SDK 不再从创建线程直接发布 | 保留创建后立即可读的语义并有回归测试 | 保持 owner-only；静态守卫防止 SDK 直接发布回归 |
| 5 个静态命令通道 | 已修复（2ea6d0f9）：EngineRuntime 拥有全部 5 个，截图通道也在 SceneRuntime 注册；无上下文时保留静态回退 | 新增运行时上下文解析和注册守卫 | 路线 2 静态对象迁移完成 |
| NetworkStateChannel | 已删除（9555b2e1）：仓库内没有读者，随无生产者的网络控制层一起移除 | 删除快照、注册和测试；`NetworkSystem` 原生方法保留 | 外部需要读取网络状态时再单独设计 |
| Editor::SignalMailbox | 已修复（3b5c1eac）：EngineRuntime 拥有 mailbox，无上下文时回退静态实例；构造器开放给 RuntimeContext | 新增上下文解析、EngineRuntime 注册和静态守卫 | 保持 SceneRuntime 不拥有编辑器桥 mailbox |
| 输入事件队列 | 已修复（390fc85e）：EngineRuntime 通过安装函数拥有队列，无上下文时回退静态队列 | 新增安装守卫、上下文生命周期和事件语义测试 | 保持 SceneRuntime 不安装脚本输入队列 |
| ThreadPool | 已修复（49b6dd3e）：EngineRuntime 和 SceneRuntime 都拥有自己的池，无上下文时回退静态池 | 新增双 runtime 注册和上下文生命周期测试；显式 start/stop 保持 | 保持调度/队列行为不变 |
| SyncBoundaryChannel | 已修复（cc0a94ff）：EngineRuntime 通过安装函数拥有边界状态，无上下文时回退静态边界 | 新增上下文安装守卫和边界统计归属测试 | 语义仍为复合边界，后续路线 3 再评估拆分 |
| NetworkIdentityRegistry::register_actor | 已修复（fffffbe5）：身份构建请求走 sync boundary，网络线程不再读取组件 | 增加 owner-boundary 注册回归测试和静态守卫 | 保持 owner-side 构建；新注册路径不得绕过 sync boundary |
| 重复的票据/回执实现 | CommandTicket 作为新代码的 owner-bound 完成票据；PythonRuntimeTicket、SurfaceCompletionTicket 保留各自边界的适配器，但完成状态共用 Kernel::CompletionSlot | 已补充语义注释和规则；NetworkReplyQueue 已随无生产者的网络控制层删除（8eb89f8c）；Python/Surface 的一次性完成与等待机制合并（ec52cfd5）；surface removal 的 promise 路径合并到 removal ticket（23b179fa）；截图请求迁移到 CommandTicket（e7521783） | 路线 3 只合并可验证净减代码的实现；截图以接口一致性为准，不要求净减 |
| SharedDataHub 混合职责 | 快照、命令缓冲、mutex map、标量混在一起 | 已在类头明确三组 API；图像写租约表（02adeb3b）、相机/变换/几何快照存储（68f83d29、32e99609、97daf396）、变换 inbox（98607e4b）、相机 inbox（5e855549）、叶子状态（c9a96adb）已提取；剩余 registry-backed helpers 和公开 `skinned_output_mutex` | 路线 3 再决定是否继续拆分 registry-backed helpers |
| EventStream 使用不均衡 | 当前主要承接关闭事件；编辑器信号走独立 mailbox | 不为了统一而替换；明确两套语义 | 后续按真实事件需求决定 |
| SyncBoundaryChannel 混合语义 | 出站帧/身份请求等待和入站不等待写在同一类 | 标注为复合边界；身份构建也走这条 owner 请求路径 | 路线 2/3 再决定是否拆分 |
| 等待策略不统一 | 150ms、deadline、无 deadline、liveness、future 混用 | 先按三种等待类别标注；新代码遵守规则 | 只统一新代码，不强迫迁移旧实现 |

## 8. 分阶段实施

### Phase 0：规则和分类（本方案，不改代码）

- 审阅并确认本设计。
- 本方案通过后，把语义分类补进[通信清单](<communication-inventory.md>)或后续设计文档。
- 不修改源码、不提交代码。

### Phase 1：低风险约束，不改行为（已完成）

目标：让规则可以被检查，不引入运行时行为变化。

- 在现有类型附近补充语义注释，例如：
  - 帧交接类型标注为 Handoff；
  - `CommandBoundary` 标注为生命周期状态；
  - `SyncBoundaryChannel` 标注为复合边界。
- 在代码审查/提交检查中加入“通信分类”检查项。
- 只对新增代码执行规则；不重命名现有类型。
- 复用现有测试和静态守卫，不新增一套框架或目录。
- 静态守卫确认两个 runtime 注册运行时拥有的命令通道（8332fa50）。
- Phase 1 的退出条件：新增通信路径必须能填写第 9 节的检查表；现有测试保持通过。

### Phase 2：低风险契约修复（逐项审批，单独设计/测试）

按风险从低到高：

1. **CameraSnapshot seed 单发布者违规（已完成，b996bada）**
   - 已改为结构命令 owner 路径在相机创建时播种快照；SDK 不再从创建线程直接发布。
   - 保留创建后、首次 Optics tick 之前的可读语义；`StructuralCommandTests`、`SdkCameraTests` 和 `InteractionBoundaryTests` 覆盖。
2. **网络身份注册的 owner 读取（已完成，fffffbe5）**
   - `NetworkIdentityRegistry::register_actor()` 不再内联读取组件；身份构建请求在现有 sync boundary 的 owner tick 边界执行，网络线程只接收构建结果并写注册表。
   - `network_identity.h` 不再包含 ECS registry 访问；`NetworkSyncBoundaryTests` 覆盖非 owner 调用必须等待边界，`NetworkIdentityRegistryTests` 保持并发注册语义。
3. **SharedDataHub API 分组（已完成，文档级）**
   - 在 `shared_data_hub.h` 类头明确 Snapshot 读模型、写入收件箱、直接共享叶子状态/租约三组 API。
   - 没有物理拆分；物理拆分和接口迁移仍属于路线 2。
4. **票据协议整理（已完成，规则级）**
   - `CommandTicket` 标明为进程内 owner-bound 请求的统一完成票据；内置等待策略由调用方/边界决定。
   - `PythonRuntimeTicket`、`SurfaceCompletionTicket` 保留各自边界的适配器；两者的一次性完成与等待机制已合并到 `Kernel::CompletionSlot`（ec52cfd5），公开语义不变。

Phase 2 每个项目都必须单独确认“是否值得做”，不能为了统一而引入新的大抽象。

### Phase 3：路线 2/3（后续项）

已完成：

- 5 个静态命令通道以 `RuntimeContext::find<T>()` + 静态回退接入运行时；EngineRuntime 拥有全部，SceneRuntime 拥有截图通道（2ea6d0f9）。
- `Editor::SignalMailbox` 由 EngineRuntime 拥有，无上下文时回退静态实例（3b5c1eac）。
- 输入事件队列由 EngineRuntime 安装到运行时，无上下文时回退静态队列（390fc85e）。
- `ThreadPool` 由 EngineRuntime 和 SceneRuntime 各自拥有，无上下文时回退静态池（49b6dd3e）。
- `SyncBoundaryChannel` 由 EngineRuntime 通过安装函数拥有，无上下文时回退静态边界（cc0a94ff）。
- 无生产者的网络控制命令层（`NetworkCommand`/`NetworkCommandChannel`/`NetworkReplyQueue`）已删除（8eb89f8c）；无读者的 `NetworkStateChannel` 也已删除（9555b2e1）。`NetworkSystem` 原生方法保留。
- 删除 `SharedDataHub::set_pinned` 和 `NetworkIdentityRegistry` 已失效的 `SharedDataHub` 依赖（aa9648d0）。
- Python runtime 与 surface 生命周期票据的一次性完成和等待机制合并为 `Kernel::CompletionSlot`，公开 API 和超时语义不变（ec52cfd5）。
- surface removal 只保留 `SurfaceCompletionTicket`；`DisplaySurfaceCommand::done` promise 和 `SurfaceLifecycleAcks` 的移除 promise 列表已删除（23b179fa）。
- 截图请求改为携带 `Kernel::CommandTicket`，SDK 通过 ticket 的 `ready()`/`result()` 轮询；`std::promise<bool>`/`shared_future<bool>` 路径已删除（e7521783）。

待办：

- 继续拆分 `SharedDataHub`：图像租约表（02adeb3b）、相机/变换/几何快照存储（68f83d29、32e99609、97daf396）、变换 inbox（98607e4b）、相机 inbox（5e855549）、叶子状态（c9a96adb）已提取；剩余 registry-backed helpers 和公开 `skinned_output_mutex`。
- 统一所有 request/reply 实现。
- 统一 namespace/类名。

## 9. 新增通信路径检查表

每次增加或修改通信机制，必须回答：

- [ ] 它属于哪种传输形态：Command / Snapshot / Event / Owner Task / Handoff / Mailbox / 直接共享状态？
- [ ] 被修改状态的所有者线程是谁？
- [ ] 生产者是谁，消费者是谁？
- [ ] 队列策略：FIFO、LatestWins、按字段合并，还是不排队？
- [ ] 完成方式：不等待、CommandTicket、Mailbox ticket、future、其他？
- [ ] 等待策略：无等待、DAG liveness、外部 deadline；默认值和上限是多少？
- [ ] DAG 停止/宿主退出时如何结算未完成操作？
- [ ] 生命周期：RuntimeContext、系统、进程静态、其他？
- [ ] 是否新增了常驻线程、静态单例或通用通信类型？如果是，为什么现有机制不能复用？
- [ ] 是否更新了[通信清单](<communication-inventory.md>)？
- [ ] UI/CEF/SDK/网络边界是否保持不变？

## 10. 完成标准

- 现有通信路径都有明确的语义分类、所有者、生产和消费位置、等待规则和生命周期。
- 新代码不再把帧交接、快照、请求应答和命令混称为同一种 Channel。
- 本阶段不改外部 API、不改主要行为、不增加线程、不增加通用总线。
- 例外有清单、有后续方向，不会在代码里继续无声扩散。
- 后续 Phase 2 每项修复都有独立测试和验收，不和本规则方案打包成一次大改。

## 11. 后续待确认

已确认：本方案作为后续通信改动的基线；Phase 1、Phase 2 已完成；路线 2 的静态所有权迁移已完成。

仍待单独设计/决定：

- SharedDataHub 是否继续物理拆分 inbox。
- 旧票据适配器是否迁移到统一实现。

---

本文是方案设计稿，尚未提交；当前工作树中的实现不因本文改变。
