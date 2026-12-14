# 命令、事件与快照

本文是跨线程交互的约定。新增跨线程能力时先按这里的分类选通道，不要再用“事件”承载请求。

## 三条通道

| 通道 | 语义 | 方向 | 线程模型 | 典型类型 |
|---|---|---|---|---|
| Command | 请求某个系统“做一件事” | 任意生产者 → **唯一 owner** | 生产者 push；owner 在自己的 tick 开头 drain | `AcousticsPlayCommand`、`OpticsScreenshotCommand`、`DisplaySurfaceCommand`、`UiShowWindowCommand` |
| Event | 已经发生的事实 | 发布者 → 0..N 个观察者 | EventStream：异步队列，订阅者按需拉取 | `EngineShutdownEvent` |
| Snapshot | 可读状态 | owner → 任意读者 | owner 在 tick 边界 publish；读者读共享快照 | 相机、变换、几何场景、Optics/Acoustics/Mechanics/Network 快照 |

### Command

- 定义在 owner 的 `src/systems/<owner>/<owner>_commands.h`，不要放进全局目录。
- `Fifo`：离散、顺序有意义的操作（注册/移除、播放/停止、截图）。
- `LatestWins`：状态型、可合并的操作（帧、拖拽、滑条）。
- 允许携带 `std::shared_ptr<std::promise<...>>`、deadline、票据；完成语义由 owner 兑现。
- 生产者只 push，不执行副作用；owner 只在自己的消费线程 drain。
- 容量有界；`push` 返回 false 时生产者应处理（至少让 promise 失败），不要静默丢弃。

### Event

- 只用 `EventStream`（异步、每订阅者队列），不再提供同步 `EventBus`。
- 事件是过去式事实，不携带 promise/回调，不要求任何观察者执行动作。
- 当前唯一的跨系统事件是 `EngineShutdownEvent`（`src/kernel/engine_events.h`）。

### Snapshot

- 用于“读状态”而不是“通知变化”，避免为了同步状态而发明事件。
- 例：`GeometrySystem::get_actor_load_state()` 直接查询驻留状态；相机/变换等走 `SnapshotChannel`。
- 快照有 ≤1 tick 的延迟，和 DAG 的 tick 顺序一致。

## 禁止

- 用同步发布/订阅做跨系统请求或写操作（handler 会跑在发布线程上）。
- 在事件结构里放 promise、回调、`void*` 生命周期票据。
- 在命令结构里再包一层“事件” DTO。
- 用 `event_bus() != nullptr` 当作“内核已就绪”来判断是否 push 命令。

## 现状（2026-12）

- 同步 `EventBus` 已删除；`IEventStreamRegistry` 是所有 `EventStream<T>` 的中央注册表。
- `src/events/` 目录已移除；`EngineShutdownEvent` 放在 `src/kernel/engine_events.h`。
- 已命令化：音频播放/停止、截图、显示 surface/帧、脚本启动后显示窗口。
- 已状态化：Actor 驻留由 Mechanics 直接查询 Geometry，不再通过事件镜像。
