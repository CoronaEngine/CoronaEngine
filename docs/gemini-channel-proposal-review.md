# Gemini「跨线程通道一步到位统合」方案评审

> 评审对象：
> - `E:\下载\coronaengine-跨线程通道一步到位统合重构文档.md`
> - `E:\下载\Kernel 通用多泳道通道头文件.cpp`
>
> 评审基准：当前 `feat/scene-command-pipeline` 工作区。

## 1. 结论

**方向值得保留，但当前方案不能按“一步到位、删除旧类、无过渡壳”的方式直接落地。**

可以把该方案拆成四个独立问题：

1. 通用多泳道容器 `Channel<LaneSpecs...>` 是否值得作为通道的统一外壳；
2. `on_drop` 是否应作为 `CommandBuffer` 的统一丢弃/停机结算协议；
3. 哪些通道可以只做“同 owner 容器归并”；
4. 是否要把 Snapshot、邮箱、SyncBoundary 也重构成通道。

第 1、3 项适合做容器层重构；第 2 项有价值但必须独立设计；第 4 项是明显的行为/性能/API 改造，不能算通道整理。

## 2. 值得肯定的部分

- 按 lane 保留独立的 `CommandBuffer`、独立策略、独立容量和独立锁，这个方向是对的。
- `SceneIngressChannel`、`OpticsChannel`、`AcousticsChannel`、`DisplayChannel` 等分组基本对应“同一 owner、同一消费点”的通道，适合做容器级归并。
- `Channel` 与 `RuntimeContext` 的解析模式与当前通道的静态回退模式一致。
- `on_drop` 解决了一个真实问题：命令因队列满、淘汰、清空或 runtime 停机被丢弃后，带票据的等待方不能永久悬挂。

## 3. 阻止直接落地的具体问题

### 3.1 编译级问题

`Channel` 当前使用了：

```cpp
std::tuple<typename Specs::buffer_type...> lanes_;
Channel() : lanes_(typename Specs::buffer_type(Specs::capacity)...) {}
```

但当前 `CommandBuffer` 不可拷贝、不可移动（内部有 `std::mutex`，且拷贝构造被删除）。`std::tuple` 从临时 `CommandBuffer` 构造元素需要移动/拷贝，这个 `Channel` 头文件本身无法按当前写法实例化。

需要改成逐个成员/in-place 的 lane holder，或其他不依赖 `CommandBuffer` 临时对象的构造方式。

### 3.2 `on_drop` 目前只是提案，不在代码里

当前 `CommandBuffer` 没有 `on_drop`、没有析构清理，也没有调用任何 drop 钩子。提案中的第 2 节是未实现的补丁；如果直接上第 3 节的 `Channel`，`clear`/析构不会结算票据。

此外，提案中没有覆盖这些边界：

- `LatestWins` 发生 `merge` 时，被覆盖/替换的旧命令里的票据如何处理；
- FIFO 队列同一个 key 有多条命令时，`erase` 是否要逐条结算；
- 结算动作是否必须在队列锁外执行，避免回调/通知导致锁反转；
- 多个完成票据类型如何统一结算。`CommandTicket` 的失败/放弃、`SurfaceCompletionTicket` 的 `cancel`/`fail`、`PythonRuntimeTicket` 的处理并不存在共同的 `abandon()` 接口；
- `on_drop` 标成 `noexcept` 是否安全：票据结算可能分配字符串、加锁或通知；
- 命令在 `push` 失败时所有权归谁、`on_drop` 调用的时机。

### 3.3 示例代码与当前 API 不匹配

- 示例中的 `SurfaceCompletionTicket` 没有 `abandon()`；它有的是成功、失败、取消语义（`succeed`/`fail`/`cancel`），不能用统一 `abandon` 处理。
- `UiFrameKey::merge` 的示例签名与当前 `CommandBuffer` 对 merge 的探测不匹配：当前探测要求第二参数是 `const Command&`，示例给的是非 const 左值。
- 文档中的 `StructuralCmd`、`SceneCmd`、`OpticsCmd` 等是占位名；当前实际类型是 `StructuralCommand`、`SceneCommand`、`OpticsUpdateCommand` 等，不能原样使用。
- `UiFrameKey::merge` 示例改变了当前语义。当前 `UIFrameCommand` 只有在两张帧的 `image_handle` 相同时才保留 first-present ticket；示例无条件保留旧 ticket，等于把一个图像生命周期的票据带到了新图像生命周期。这个变化需要重新验证，不应作为“行为 100% 一致”的迁移。

### 3.4 删除 7 个 SnapshotChannel 不是通道统合

这是方案中风险最大的部分。

- 7 个 Snapshot 是跨线程读模型，当前消费者包括 SDK、编辑器、脚本等；不是所有读者都在 DAG 线程。
- 方案提出在 DAG 每帧尾部增加 `SyncQueryTag` / Sync Point 直接读 ECS，但没有给出：
  - query 的返回通道或票据协议；
  - 等待方的 deadline/liveness/取消语义；
  - 非 DAG 线程如何安全调用；
  - 如果调用方已经持有锁，如何避免同步等待死锁；
  - 与现有 SDK/editor 非阻塞读取的延迟、吞吐差异；
  - `SyncQueryTag` 与四阶段 pipeline 的先后关系和 owner task 归属。
- 当前没有 `SyncPoint` 基础设施；“DAG 每帧尾部同步窗口”需要单独设计和验证，不能当作通道模板迁移的附带工作。
- 删除 Snapshot 会改变公共读取路径和性能模型，不符合“无使用/性能影响”的重构前提。

建议：**Snapshot 保持独立；如果未来确实需要同步查询，先单独设计 SyncQuery 协议，再评估是否减少某个 Snapshot。**

### 3.5 把邮箱/SyncBoundary 塞进普通 FIFO lane 会丢语义

- `Editor::SignalMailbox` 不只是入站 FIFO：它还有结果侧、pending 请求、按 id 结算和超时/丢弃语义。`PythonIngressChannel` 目前只有一个请求 lane，没有结果/结算 lane。
- `InputEventQueue` 带有效性检查过滤；变成普通命令 lane 会丢失过滤时机和消费者行为。
- `SyncBoundaryChannel` 不是普通命令队列：出站帧请求和身份请求有 owner-bound `StructuralRequest` 结算、放弃和 liveness；远端写入是按 key 合并并排队。提案给了 `NetInboundRemoteWriteTag` 的 FIFO lane，会改变容量、淘汰和去重语义。
- `SyncBoundaryChannel` 的调用方可能等待 tick 边界、也可能直接丢弃；这些不是 generic FIFO lane 的职责。

结论：这些边界要么保持专用类型，要么先抽象出统一的“请求/完成协议”；不能先换成普通 FIFO 再补语义。

### 3.6 “一步到位删除旧类”风险过大

提案要求直接删除 13 个通道类、`SignalMailbox`、`InputEventQueue`、`SyncBoundaryChannel` 及安装函数，再靠编译器报错全量替换调用点。问题是：

- 这些类型同时是生产者、消费者、测试和静态守卫的 API；
- `RuntimeContext` 的拥有关系、静态回退、`Channel` 的新类型解析都要同步修改；
- 调用点很多，顺序、票据和边界语义很难在一次大改中同时验证；
- 没有过渡别名/包装层时，任何遗漏都会变成大面积编译失败，而不是可回滚的小步变更。

## 4. 建议的修正路线

### Phase 0：先做可回滚的容器层

- 保留旧通道类型和调用点。
- 先实现一个**仅作为容器**的 `Channel<LaneSpecs...>`，每个 lane 仍是独立 `CommandBuffer`。
- 解决非 movable lane 的 in-place 构造问题。
- 只先接入一个低风险分组，例如 `OpticsCommandChannel` + `OpticsScreenshotCommandChannel` 的容器归并；旧 API 可以用别名/轻量包装保留。
- 不改变现有队列策略、锁数量、容量和顺序。

### Phase 1：单独做 `on_drop` / 票据丢弃协议

- 先定义统一的“命令丢弃时如何结算”约定。
- 枚举所有带票据命令和其对应 key/trait。
- 覆盖 FIFO 满、LatestWins 淘汰、merge 替换、erase、clear、runtime 停机。
- 明确锁外结算、幂等结算、`noexcept` 边界和析构顺序。
- 在 `CommandBuffer` 上单独测试；不要和通道类型迁移混在一起。

### Phase 2：按顺序做容器归并

优先级建议：

1. `OpticsCommandChannel` + `OpticsScreenshotCommandChannel`；
2. `DisplaySurface` + `OpticsFrame` + `UIFrame`（三 lane 顺序保持不变）；
3. 再考虑 Scene 的阶段通道（`Structural` 单独保留，先只评估其余三阶段）。

这一步的目标是减少 `RuntimeContext` 注册类型，不减少实际队列/锁；因此性能不会变差，也不应该宣称性能提升。

### Phase 3：再评估真正的队列合并

- 只有 `OpticsFrameCommandChannel` + `UIFrameCommandChannel` 具备同 consumer、同策略、同锁模型的理论合并条件。
- 必须解决 kind、per-kind key、UI first-present merge、容量、entry 大小、两个生产者共享锁竞争等问题。
- 用 benchmark 和顺序回归测试决定是否值得，不要作为“统合”默认目标。

### Phase 4：Snapshot / SyncBoundary / 邮箱另立设计

不要和第 1–3 阶段混在一起。尤其：

- Snapshot→SyncQuery 要单独论证，不能拿来证明通道统一；
- SignalMailbox/InputEventQueue/SyncBoundary 要保留各自结果、有效性过滤、等待和合并语义，除非先设计出通用请求/完成协议。

## 5. 给 Gemini 的具体问题

1. `Channel` 如何避免从不可移动的 `CommandBuffer` 构造 `std::tuple`？请给出可编译的 lane holder 方案。
2. `on_drop` 的统一结算接口是什么？如何兼容 `CommandTicket`、`SurfaceCompletionTicket`、`PythonRuntimeTicket` 和 `CompletionSlot`？
3. LatestWins merge 替换旧命令时，旧票据如何结算？FIFO 同 key 多条命令的 `erase` 如何逐条结算？
4. `SyncQueryTag` 的请求/响应、等待、liveness 和调用线程协议是什么？“SyncPoint”具体在哪个 owner 任务和阶段执行？
5. `SignalMailbox` 的结果侧和 pending 匹配关系放进哪个 lane？`InputEventQueue` 的过滤发生在生产端还是消费端？
6. `SyncBoundary` 的 remote write 为什么可以变成 FIFO lane？它当前的 coalescing、容量和淘汰语义如何保留？
7. `UiFrameKey::merge` 为什么不再比较 `image_handle`？请对照当前 first-present ticket 的生命周期语义解释。
8. 这次重构的目标是减少通道类型、减少实际队列/锁，还是统一完成票据？三者需要分别度量。
9. 是否接受分阶段迁移？如果必须一次删除旧类，如何提供回归测试、性能基线和回滚点？

## 6. 最终建议

不要直接采用“删除旧通道类 + 删除 Snapshot + 合并边界/邮箱”的一步到位方案。

**推荐的第一刀**：先把通用 `Channel<LaneSpecs...>` 实现成独立容器，并只迁移 Optics 这两个同 owner 通道；同时单独实现 `on_drop` 票据结算。等这两项稳定后，再评估 Display/Scene 的容器归并。Snapshot、SignalMailbox、InputEventQueue、SyncBoundary 单独处理。
