# Web 接口层的决定记录

<!-- HISTORICAL-DOC: 本文记录的是 typed V8 / Web 接口层（8 命名空间 / 54 方法）的设计决定，该接口层已随 `959577cf refactor(ui)!` 删除。当前 CEF → C++ 的通道是 `window.coronaNative`，实现见 src/systems/ui/cef/dynamic_bridge.cpp；现行契约状态与已删除项见 docs/interface-contract.md。 -->

契约本身是**手工维护的快照**，见 [interface-contract.md](interface-contract.md)：8 个命名空间、
54 个方法，以及三条边界和失败码表。权威来源是 `editor_operation_table.h` 与 Python 绑定源码。
这份文档只记**为什么**它长成这样——哪些看似能合并的东西合并了，哪些被明确否决并保留。

## 1. 三条边界

| 边界 | 形态 | 规模 |
|---|---|---|
| Web → C++ | `window.corona.<ns>.<method>`，typed V8 | 8 命名空间 / 54 方法 |
| Web → Python | `corona.bridge.call(信封)`，JSON | 2 个服务 + bridge |
| C++ → Python | `CoronaEngine` 模块的 host-support `m.def` | 7 个具名入口 + `InputEvent` 载荷 |

所有名字都是具名函数；没有任何"按名字分发"的通用入口（见第 3 节）。Web 面与 Python 的
两组导出互不重叠，各自的声明处是唯一的：Web 是 `editor_operation_table.h`，Python 是
`embedded_python/runtime` 里真正调用它们的代码。**手写名单与逐名校验都已删除**（见第 6 节
末尾）——契约文档是一份手工快照，`python_surface.py` 只剩"不许回来"的名字和分组顺序。
脚本对象模型（`CoronaEngine.script`）曾作为第三条 Python 边界存在，
因仓内无消费者而删除——要不要重新给 Python 场景读写能力是产品决定，不是本契约的一部分。

## 2. 演进记录

| 变化 | 理由 |
|---|---|
| 窗口动词 18 → 13：`createPanel({kind})` 收掉三种面板创建，加 `setWindowPresentation` | 同一个动作，只是宿主种类不同 |
| 删 `setPanelPlacement` / `dockingPos` / `nativeDocked` | ImGui 接管停靠，这些请求没有落地点 |
| 删 `setDragRegions` | 无边框拖动声明，SDL 命中测试早已没有安装者 |
| `close` + `closeTab` + `closeCameraView` → `close(identity?)` | 三种身份，一个动作；回复统一为 `{closed: n}` |
| `resizeCameraView` → `setWindowPresentation({width,height})` | 尺寸就是一种呈现状态 |
| `suspendCameraViews` → `close({sceneId})` | 复数关闭是 `close` 的第二种身份 |
| `focusTab(tabId)` → `focus({panelId})` | 和 `close` 用同一个稳定身份 |
| `files` / `input` / `projectSettings` 折叠进 `project` / `viewport` / `scene` | 一个方法一个命名空间没有意义 |
| `audio.playResource|playActor|stopResource|stopActor` → `audio.play|stop` | 两个动作，按身份区分资源或 Actor |
| 删 `getCurrent` | 没有产品消费者；身份来自 `createPanel` 返回值和 URL 参数 |
| 删 `minimized` 等死字段与死函数 | 没有写入路径或没有读取方 |

结果：**65 → 58 个方法**，窗口面从 18 降到 6。（此后又收敛到 54 个方法 / 8 个命名空间，
见第 1 节表与第 4 节的边界表；本行保留当时的迁移结果。）

## 3. 明确否决并保留

| 提议 | 为什么不做 |
|---|---|
| 通用 `command({...})` 总入口 | 就是已经删除的 manifest 模式：名字变成数据，守卫和类型都失效 |
| `scene.*` 全部改成单对象请求 | 20 多个方法的迁移成本大于一致性收益；位置参数在热路径上更紧凑 |
| `SceneReply` 改 `std::variant` | 30 个字段每一个都被绑定读取；变体只改变形状，不减任何载荷 |
| `createActor` / `deleteActor` / `updateActor` 与相机同名方法合并 | 两者的载荷结构不同，`kind` 只会把类型清晰度换成字符串分支 |
| 保留 `getCurrent` | 新页面应当用 `createPanel` 的返回值和打开时带在 URL 上的 `panelId` |
| 面板接受 `x` / `y` 或相机身份 | 接受却静默丢弃是陷阱；现在是 `INVALID_ARGUMENT` |
| 资源音频接受 `archive_session` | 资源播放是全局的；现在是 `INVALID_ARGUMENT` |

## 4. 身份词汇

| 名字 | 稳定性 | 用途 |
|---|---|---|
| `panelId` | 稳定 | 打开、关闭、聚焦、广播都用它 |
| `windowToken` | 随这一次创建生灭 | 同一次创建的令牌：`createPanel` 返回值与 `onClosed` 负载对齐；重开后不同 |
| `sceneId` + `cameraId` | 稳定 | 相机窗口的身份 |

主工作区不是面板：它不能 `close` 自己，也不能被当作面板关闭；它可以关/聚焦任何面板。

原始的 CEF `tab_id` 不再出现在 Web 接口上：它是浏览器层的内部编号，暴露出去让调用方
把它当身份用。`windowToken` 是每次创建时分配的递增令牌，只服务"我开的那扇窗还在吗"这个问题；
需要"是哪块面板"时一律用 `panelId`。

## 5. 失败形状

拒绝码的**唯一声明处**是 `tests/tools/rejection_codes.py`（基础设施 5 个、窗口 2 个、场景/归档 31 个、
bridge 4 个，共 42 个），守卫 `tests/tools/test_rejection_vocabulary.py` 保证源码只发这些码，契约文档的失败码表
由它生成。扫描器覆盖 `error_code = "…"`、`fail("…")`、`reject(…, "…")`、`RejectPromise("…")` 和
`ValidationError` 的 `return {"CODE", "message"}` 等写法。后两条都是漏了之后补上的：
`fail("…")` 漏掉过 `ACTOR_VERSION_CONFLICT` 和另外 6 个场景码；花括号形式漏掉了
`DUPLICATE_ACTOR_NAME`、`DUPLICATE_CAMERA_NAME` —— 这两个码一直经
`fail(invalid.code.c_str(), …)` 原样到达 Promise 拒绝，却不在词表也不在契约里。

Python 服务的失败分成两类，分界是"谁的问题"：

- **业务拒绝**（会话过期、只读、路径越界、目标已存在）是**数据**，服务返回
  `{status:'error', code, message}`，不抛异常。这样 Web 能拿到码去分支，而不是去匹配译文。
  `ProjectArchive.file_manager` 曾经抛 `ValueError`，于是 bridge 把它压成 `SERVICE_FAILED`，
  原因只剩 message 里的字符串——2026-11 改成了和其它两个服务同形的返回。
- **传输/服务失败**（信封坏、服务没启动、Python 抛未预期异常）才拒绝，码是
  `SERVICE_UNAVAILABLE` / `SERVICE_FAILED`，原因在 message。

**两个层级**：`STABLE`（20 个）是调用方可以据此分支的码——重试、刷新、禁用控件；其余是
**细节码**，照常拒绝，但只应进日志，可能随实现改名或合并。`tests/tools/test_rejection_vocabulary.py`
还会扫描前端，禁止它按细节码分支。

**回复版本**：分页读（`readModelNodes`）与写（`setModelNodeState`）的回复都带 `actor_version`。
消费方以它为围栏：比已应用版本旧的回复与已确认的编辑合并（确认值优先），而不是整页替换掉编辑；
这是"整页替换 + 异步读"不丢编辑的顺序规则，也是 model-node 面板不再需要重试点击的原因。

页回复**按 node_index 合并**而不是整页替换：未变的节点保留原对象（Vue 不会重排整行），
offset 0 的回复仍是该范围的权威（少掉的节点会消失），后续页只覆盖它覆盖的那一段，因此重叠页不会
把节点重复插入。

写入被 `ACTOR_VERSION_CONFLICT`（或 `CONFLICT`）拒绝时，消费方重读该页拿到当前版本、**重试一次**；
再失败就重读展示权威状态。所以这两个码进了稳定码表：它们对应一个明确的动作（重读+重试）。

**上下文释放时的挂起调用**：`CoronaV8Endpoint::release()` 直接丢弃未完成的请求，不做
`RejectPromise`。尝试过在释放回调里拒绝，但那会在单进程 CEF 里调用已释放的 V8 上下文而崩溃
（冒烟在 pick 阶段丢掉 CDP 连接）。等待这些 Promise 的页面正是被销毁的那个，丢弃是安全的
settlement；C++ 侧的所有者另走 `cancel_context` 取消工作。

前端 facade 负责把话说到 Web 程序员的语言：`editorApi.files.*` 收到 `{status:'error'}` 就抛出
带 `error.code` 的 `Error`（`fileOp` 一处），调用方的 `try/catch` 统一处理，不必各自解析回复字段。

## 6. 改动一个接口的固定流程

> 这一节记录的是删除前（typed V8 时代）的流程，其中的脚本与操作表已不存在。

1. 改 `src/systems/ui/cef/`：读者、注册、执行三处。
2. 如果要改方法名，只改 `editor_operation_table.h`（`static_assert` 会盯行数）。
3. 没有可重新生成的清单：`editor_operation_table.h` 与绑定源码就是权威。
   `docs/interface-contract.md` 是手工快照，想让它跟上就手动改。
4. 改 `tests/integration/web_messages_cef_smoke.mjs`（调用与 `typeof` 断言会被守卫检查）。
5. 前端：改 facade → 推送 CoronaEditor → `python build_tools/dev.py pin editor <sha>` →
   `python build_tools/dev.py editor-sync`。
6. `python -m pytest tests/tools` 与 `ctest`。
7. 真机验证：构建 examples 运行时并跑 CEF 冒烟（见 [integration-smoke.md](integration-smoke.md)）。

**已删除的两类机械校验**：接口行数 ratchet（测文件大小）与"代码 ↔ 手写名单逐名相等"
（`test_editor_operation_table.py` 及另两个守卫里的逐名比对）。它们共有的毛病是"改接口必改
名单"，而失败信息只说两边不一样。现在方法集合的事实来源是操作表本身，文档只是它的手工快照；
名字真的写错时，编译期（`static_assert`、`SetValue` 拼写）与冒烟会先报。

## 7. 现在的守卫

守卫就是 `tests/tools/` 下的测试，文件名即主题；没有登记表，也没有生成器或文档闸门——一张靠
人工维护的守卫清单只会过期，而登记本身不证明任何事。

覆盖重点：拒绝码词表、集成脚本（调用与 `typeof` 断言）、前端 facade（存在性、唯一入口、
一一映射）、前端回归文件、Python 面的删除与安装顺序、pin 工具。**没有守卫逐名比对接口面**：
名字的事实来源是 `editor_operation_table.h` 与绑定源码，文档只是它们的手工快照。行数 ratchet
曾经也在其中，后来删掉了：它测的是文件有多大——一个"涨就要写理由"的守卫，每次特征改动都要
人工记账，却抓不到它真正关心的东西（多一个方法、少一个方法）。

## 7.1 Web→Python 的业务拒绝统一为 Promise 拒绝

**决定**：`ProjectArchive` 与 `ProjectFiles` 的业务拒绝（归档过期、只读、文档 CAS 冲突、
非法文档路径、运行中占用、无效参数、文件操作失败）一律以 **Promise 拒绝**到达 Web，
`error.code` 就是业务码。Python 侧抛 `BridgeError(code, message)`，dispatcher 把它写成
`CODE: message`，C++ 桥从消息前缀取码；前端只写 `try/catch`，不再判断
`{status:'error'}` 或 `{success:false}` 的返回值。

**理由**：此前同一个桥有三种失败形状（`{status:'error'}`、`{success:false}`、抛异常），
`fileOp` 之类的 facade 要把值转成异常，漏掉一处就让调用方拿到"成功返回的错误对象"。

**例外**：`FileScripts` 的回复是**运行状态记录**（`status` 是
`starting/running/completed/error` 状态机），Blockly 面板按状态渲染，因此按值返回；
它的 `REQUEST_CONFLICT`、`SCRIPT_CHANGED` 等码属于数据，不属于拒绝通道。

**代价**：`commit_document` 的 CAS 冲突从"返回值"变成"拒绝码"，`DOCUMENT_CONFLICT`
进入词表并**提升为 STABLE**（前端要按它重试，属于可分支的决定）；`cabbageDomain.js` 的提交
循环改为捕获该码后重试。
`NO_ACTIVE_PROJECT`、`INVALID_PROJECT_DOCUMENT`、`RUN_ACTIVE` 也随之进入词表。

## 7.2 写回复不阻塞 UI 线程

**决定**：`setActorIkChains`（以及后续同类写）在入队命令后立即回复，回复里的
`ik_chains_revision` 是**这次写入目标**的 revision（当前快照 + 1），不是"已经应用"的
revision。命令在 Geometry 所有者的下一个 tick 应用，之后的读取会带回应用后的 revision。

**理由**：此前为了"写后读一致"在 CEF UI 线程上做最多 100×1ms 的有界等待。这在 Geometry
繁忙时会冻住整个编辑器（CEF UI 线程就是渲染线程），代价远大于它保证的那次读。

**客户端契约**：写回复是乐观确认；需要确认应用时，读一次 `readActorRig` 并比较 revision。
并发写者会让第一次写以 `CONFLICT` 拒绝（`expected_revision` 不匹配），面板重载后重试。

## 7.3 暂不提供批处理接口

**决定**：当前不添加 `scene.batch` 或通用的 `{method, args}` 操作列表。

**理由**：编辑器目前没有多 Actor 同时写的产品路径（选择是单 Actor，属性面板也只写一个），
为不存在的调用方加接口只会多一份要保持一致的契约；而通用操作列表本质上是"名字变成数据"，
正是已经删除的 manifest 模式。真正出现多 Actor 编辑时，加**领域特定**的批处理
（例如 `setActorTransforms({actorGuids, ...})`，一条命令、一个版本栅栏），而不是通用批处理。

## 7.4 Web→Python 服务调用不设超时

**决定**：`invoke_python_script_service` 不再接受 timeout 参数，所有服务调用都一直等到
Python 应答：桥（`EditorBridge.call`）、归档读写、项目文档、脚本状态/运行/停止都一样。
`PythonRuntimeCoordinator` 里带超时的 `submit_and_wait(request, timeout)` 保留给测试和
生命周期控制（Python 关闭请求仍用 2.5 秒）。

**理由**：超时并不能解锁 UI——`bridge.call` 在 CEF UI 线程（=渲染线程）上同步等待 Python
执行，挂起时这 300 秒里编辑器同样是卡死的；它只会把"永久卡住"变成"300 秒后报错"，还会
误杀合法的长操作（大项目打开、文档提交）。超时应该属于**操作**而不是**传输**。

**实现**：`bridge.call` 已改为**异步完成**——`cef/bridge_worker.{h,cpp}` 在专用线程上执行
`execute_bridge_operation`，V8 Promise 保持 pending，服务应答后由 worker 把结果 post 回
渲染线程 resolve。owner（CEF UI）线程不再阻塞，因此 Python 服务回调编辑器 API 时可以直接
marshal 到 owner 线程；若 owner 此刻正在另一个同步服务调用里（`EditorWaitingForPythonScope`
置位），回调照旧走就地执行分支，不会互相等待。`shutdown_cef` 先停 worker 再 `CefShutdown`。

**代价**：worker 上的一次桥调用若真的挂死，它不会完成（进程可杀）；但 editor 的其它请求
不再被它拖住——这正是异步要换来的东西。

## 8. 场景数据的读写所有权

场景数据分三类，读写的边界不同：

| 数据 | 写者 | 外部读者 | 通道 |
|---|---|---|---|
| 编辑器镜像（树、选择、`tree_revision`、环境策略） | CEF UI 线程 | 编辑器自身 | 单线程独占，无锁 |
| 场景状态（transform、可见性、模型节点元数据、构建状态、计数） | DAG 系统 | 编辑器 / 脚本 | **DAG 每 tick 发布的不可变快照**（`SnapshotChannel`） |
| 渲染资源（mesh 句柄/实例/GPU 缓冲） | Geometry / 渲染管线 | 只有渲染侧 | 引擎私有，**从不出现在场景快照或 Web 接口里** |

外部对场景状态的写入仍走命令（`TransformUpdateCommand`、`GeometryCommand`），由拥有者在
自己的 tick 内应用；外部读取不再对 `GeometryStorage` 加读锁，而是读 Geometry 在
`update()` 末尾发布的 `GeometrySceneSnapshot`（`shared_data_hub.h`）。快照只含节点元数据、
构建状态和计数，未变化的模型复用上一 tick 的节点列表，因此每 tick 的发布成本是 O(actor
数量) 而不是 O(节点数量)。`tests/tools/test_geometry_external_access.py` 守着这条边界：
UI 层出现任何 `geometry_storage().try_acquire_write` 都会失败；`try_acquire_read` 只允许
`editor_actor_projection.cpp` 里取 `AnimationPlayer` 这一处——它的每个方法（`set_sources` /
`set_paused` / `request_switch` / `snapshot`）都持自己的互斥量，是跨线程安全的控制对象，
不是场景状态；按值快照只会复制状态并多一 tick 延迟，换不掉任何锁。

这条规则的解释力：`readModelNodes` 不再可能读到重建中的半截列表；`get_mesh_count` /
`get_render_status` 只拿到计数，拿不到句柄；`set_model_node_state` 的入队校验也基于快照。
需要"写入何时真正生效"时，快照里的 `model_node_revision` 就是天然的完成锚点（尚未接成
Web 回执，见第 5 节）。

## 9. 场景成员关系的所有权

场景成员（actor / camera）只有一份可写真相，`SceneDevice` 上的列表是派生缓存：

| 数据 | 角色 | 写者 |
|---|---|---|
| `Ecs::SceneMember{scene, order, kind}` + 场景实体的 `Children` | **唯一权威**（actor 与 camera 共用） | DAG 边界上的 `apply_pending_scene_commands()`，经 `ActorWorld` |
| `SceneDevice::actor_handles / camera_handles` | **派生遍历缓存** | 只由 `rebuild_scene_member_cache()` 在同一批命令末尾重建；系统只读 |
| `SceneDevice::enabled / simulation_enabled / environment / active_camera_handle` | 场景自身状态 | 场景命令 |
| `Ecs::SceneBounds` | 场景包围盒 | 只有 Geometry 写，外部只读 |

`AddActor / AddCamera / Remove* / Clear*` 只改关系；缓存按受影响场景每批重建一次。
`DestroyActor / DestroyCamera / DestroyScene` 回收关系实体本身（device 实体由结构命令销毁，
边界先结构后场景，所以这几个命令不依赖 `SceneDevice` 仍然存在）。创建 actor 时 bundle 在
settle 前通过 `after_create` 钩子入队 `AddActor`，创建与入场景因此落在同一个 tick 边界内。

