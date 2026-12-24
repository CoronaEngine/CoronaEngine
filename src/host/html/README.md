# HTML 离屏服务

`corona::html` 负责 CEF 进程入口、离屏浏览器、输入适配和图像发布。
`corona_input_router` 负责 SDL 事件命中、焦点、鼠标捕获和输入命令投递。它只链接 SDL，通过 [Panels::InputSink](../panels/panel_input.h) 发送输入。
`corona::system::ui` 负责 SDL 窗口、ImGui 布局、原生输入法定位、Vulkan 纹理与提交。
HTML 服务和原生 UI 可以单独构建。Editor 和 Player 通过 [host_modules.cpp](../host_modules.cpp) 注册两个平级系统。启用两者时，宿主将 [HTML 适配器](html_panel_content.cpp) 作为 [Panels::PanelContent](../panels/panel_content.h) 交给 UI。原生 UI 无需包含 HTML 头文件。

| CORONA_ENABLE_UI | CORONA_ENABLE_CEF | 构建结果 |
| --- | --- | --- |
| ON | ON | 原生 UI 和 HTML 服务，宿主将两者连接 |
| ON | OFF | 原生 UI，无浏览器依赖 |
| OFF | ON | 注册 HTML 系统，无原生窗口。宿主可通过服务接口创建离屏视图 |
| OFF | OFF | 无界面宿主 |

省略 `CORONA_ENABLE_UI` 时默认跟随 `CORONA_ENABLE_CEF`，兼容已有无界面配置。

## 引擎系统

- `Corona::Html::HtmlSystem` 实现 `Kernel::ISystem`，注册名为 `HTML`。运行时通过 `kEngineSystemHtml` 选择它，完整 C++ SDK 的对应位为 `Sdk::kSystemHtml`。原来的系统位和默认场景配置保持不变。只提供场景的 SDK 不支持宿主系统。
- 进程入口调用 `Html::initialize_for_process` 后，用 `Html::create_html_service()` 创建服务，在引擎初始化前调用 `Html::register_engine_module(service)`。只使用 HTML 时不需要注册 UI。需要桌面面板时，宿主选择前端入口文件，再调用 `Systems::UI::register_engine_module(Html::create_panel_content(service, frontend_path))`。由引擎管理的服务无需调用方再执行 `start()` 或 `shutdown()`。
- `SystemManager` 按优先级降序初始化。HTML（41）的 `initialize()` 调用 `prepare()` 启动 CEF，接下来 UI（40）可以申请视图句柄、排队输入。此时尚未创建浏览器。
- 所有系统初始化成功后，`start_all()` 调用 `HtmlSystem::start()`，由 `activate()` 唤醒 HTML 线程处理积压请求。若启动前回滚，每个已申请的视图只产生一次 `Closed`，HTML 线程直接关闭 CEF。独立使用 `HtmlService::start()` 时会一次完成准备和激活。
- HTML 不加入场景 DAG，也不提供原生呈现钩子。暂停模拟时浏览器仍可处理事件。Windows 上的 `HtmlThread` 拥有独立消息循环，`HtmlScheduler` 协调事件与定时等待。在其他平台，有原生 UI 时由 UI 路由事件后推进 CEF，无 UI 时由宿主在主线程执行 `engine.pump_ui()` 推进。
- 引擎退出时，UI 先停止输入并关闭面板。HTML 随后关闭浏览器并等待线程退出，之后引擎才停止场景 DAG、回收线程池并销毁原生父窗口。HTML 的停止和关闭可重复调用。

## 面板接口

1. `PanelManager` 按面板类型、尺寸、原生父窗口申请内容。它管理窗口标题、重复打开时的焦点、布局和纹理。适配器将首页映射到 `/MainPage`，其他面板映射到 `/Panel/<类型>`，并设置透明路由。浏览器配置和服务启停只留在 HTML 模块中。
2. `InputRouter` 只接收 `InputSink`。布局变更通过 `PanelContent` 提交，几何投递成功后才能采用新的输入命中区域。独立 HTML 宿主也可直接将实现了 `InputSink` 的服务传给路由器。
3. SDL 等待前用 `prepare_wait()` 注册一次性唤醒回调。每批输入之后都调用 `poll_events()`，包括未到呈现时间的轮次。Windows 上适配器先确认本轮唤醒，再领取事件，防止清掉并发到达的新通知。其他平台在此推进主线程 CEF 消息循环，并在下一次等待前派发布局变更。
4. 到达呈现时间后，UI 通过 `take_latest_frame()` 取得只读 BGRA 帧并上传到 Vulkan。适配器直接转交原始帧引用。上传失败时 UI 可请求重绘。面板关闭只释放对应视图和纹理。

## 单进程运行

Editor、Player 和独立 HTML 宿主使用同一个 `create_html_service()` 工厂。CEF 内部线程、场景系统和引擎工作线程在同一个进程内运行，保留进程内 V8 反射桥。网页只能通过受管视图开窗，浏览器的 `window.open` 被拒绝，页面内下拉菜单等弹层仍正常合成。

主程序在插件初始化前启用禁止创建子进程的系统策略，独立 HTML 入口执行相同检查。策略无法建立或收到 Chromium 子进程参数时直接返回失败。正式宿主停用需要外部编译器的运行时热更新。单进程约束适用于单个应用实例，不限制用户另行启动其他实例。

### CEF 线程归属

Windows 上，主线程在服务准备阶段等待一条常驻 HTML 线程完成初始化。这条线程是 CEF 的 `TID_UI`，负责 `CefInitialize`、浏览器创建、输入派发、`CefDoMessageLoopWork`、`OnPaint`、CPU 弹层合成、发布、关页和 `CefShutdown`。JS 在进程内的 Renderer 线程执行。主线程暂停时，浏览器可以继续处理已经投递的命令和新绘制。新的 SDL 事件采集、ImGui 布局、Vulkan 上传及呈现仍需主线程运行。

设置为 `--single-process`、`multi_threaded_message_loop=false`、`external_message_pump=true`。服务自己创建 HTML 线程。Windows x64 上的 CEF 143.0.14 在单进程下启用内建多线程循环时，即使已收到 `OnBeforeClose`，仍可在退出时触发 `cef.mojom.BrowserManager` 的序列检查。不要把初始化、消息泵与关闭拆到不同线程。

这是针对当前 Windows 构建的兼容方案。[CEF 143 的入口文档](https://cef-builds.spotifycdn.com/docs/143.0/cef__app_8h.html)要求应用主线程负责生命周期，[上游也不支持单进程模式](https://magpcss.org/ceforum/viewtopic.php?f=6&t=15854)。升级时需重新验证实际进程数、线程归属、V8、关页和关闭返回。其余平台沿用主线程外部消息泵。

## 宿主循环

- 桌面主循环用 `Engine::poll_host()` 处理退出信号和宿主步进。场景继续由 SystemsThread 推进，主循环不等待 DAG 边界。需要场景写入落地语义的 SDK 调用者继续使用 `tick()`。
- Windows 上有两个独立的等待点。主线程等待 SDL 输入、HTML 输出或下一次呈现期限。HTML 线程等待命令、归还的帧、CEF 定时请求及 Win32 消息。正延迟替换上一个 CEF 定时请求，不能取消已排队的命令。等待上限采用 [CEF 外部消息泵示例](https://github.com/chromiumembedded/cef/blob/7499/tests/shared/browser/main_message_loop_external_pump.cc#L20-L22) 的 33 毫秒，较早的请求会立即唤醒线程。
- 主线程路由输入并领取事件。只有到达呈现期限时才回收纹理、绘制 ImGui 并提交 GPU 工作。

## JavaScript 异步调用

在 CEF 中，`camera.create` 返回 `Promise<number>`。依赖相机 ID 的操作应在 Promise 成功后执行，失败时由调用者处理错误。

```js
const api = window.coronaNative
const camera = await api['camera.create'](scene, { view: { open: true, width: 1280, height: 720 } })
api['camera.set_active'](scene, camera)
```

- 只有显式注册 `.meta("js.async", true)` 的函数使用此路径。当前仅标记 `camera.create`。C++、Python 的反射调用和 JS 的 `camera.list` 等查询仍然同步。新增标记前要确认函数可在后台线程执行，参数和结果可跨线程持有。
- Renderer 将参数转换为独立的反射值，记录函数 ID 和发起请求的 V8 上下文。引擎线程池用一个后台任务按提交顺序调用 SDK，等待场景命令完成。结果投回原上下文的任务队列，仅 Renderer 访问 V8 对象。全程在同一个进程内。线程池繁忙时，创建操作可能排队，例如启动时正在预热 GPU 管线。
- 所有页面合计最多保留 64 个未完成请求，包含等待回到 Renderer 的结果。队列满、参数转换失败或原生调用失败均拒绝 Promise。后续同步查询不会自动等待队列。
- 页面重载或关闭时清除该上下文排队中的请求和回调。服务关闭时停止接收请求，并清空队列。已开始的原生操作可能仍会生效，其结果不会交给新页面。退出时先关 HTML 服务，再停止场景系统和线程池，避免让 CEF 等待场景。

## 独立服务调用顺序

1. 在进程入口调用 `Html::initialize_for_process(argc, argv)`，有返回码时直接返回。
2. 在主线程创建并持有服务，调用 `start()`。每个进程只初始化一次 CEF。
3. 用 `create_view` 提交地址、逻辑尺寸和透明度策略。Windows 可传父窗口句柄，必须保持有效直到视图关闭。
4. 用 `post(id, command)` 投递输入、几何或可见性变更。在消费端读取 `drain_events()` 和 `take_latest_frame(id)`。没有新图像时返回空指针，显示端可以继续使用上一张纹理。
5. 调用 `close_view(id)` 关闭单个视图。退出时主线程持有服务并调用 `shutdown()`。释放浏览器引用、完成 `CefShutdown()` 并回收 HTML 线程后，宿主才能销毁父窗口。

主线程睡眠前调用 `prepare_wait(timeout, notify)`，以返回值为原生事件等待上限。`notify` 可由任何线程调用，只应投递唤醒事件。路由输入后调用 `pump()` 并读取输出。Windows 的 `pump()` 仅确认宿主唤醒，命令入队会直接唤醒 HTML 线程，`dispatch_pending()` 无需执行额外工作。其他平台仍由主线程调用 `pump()` 推进 CEF，绘制后可用 `dispatch_pending()` 派发布局变更。

### Windows 关闭顺序

1. 主线程停止接收命令，解除并等待已触发的宿主唤醒回调，通知 HTML 线程停止。
2. HTML 线程排空在途创建和关闭请求，继续推进消息循环，收到所有 `OnBeforeClose` 后释放浏览器侧引用。此时 Renderer 可能还持有页面。
3. 服务禁止新的桥接调用进入 CEF。Renderer 在 `OnContextReleased` 中释放 V8 上下文，在 `OnBrowserDestroyed` 返回后的下一轮任务中确认浏览器释放。跨域导航可能暂时存在同一 ID 的多个浏览器，所以按实例计数。
4. HTML 线程持续推进消息循环，直到 Renderer 浏览器计数及 V8 上下文数都归零，再处理最后的 UI 清理工作并调用 `CefShutdown()`。主线程等待 HTML 线程退出。任一端超过五秒未完成关闭时记录诊断并继续等待。

## SDL 输入路由

1. 宿主在布局完成后调用 `InputRouter::set_layout()`，按从前到后的顺序提交 `InputRegion`。每个区域记录视图代次、SDL 窗口 ID、窗口内逻辑矩形和屏幕原点。空视图代表原生遮挡区，可在其中指定穿透区域。ImGui 适配器在 `UpdatePlatformWindows()` 后生成这份快照，其他宿主也可以直接提供矩形。
2. 主线程每次 `SDL_PollEvent()` 取出一个事件，分别交给 `InputRouter::route()` 和 ImGui 的 SDL 后端。路由器使用最近一次提交的布局，按事件顺序更新状态。点击立即切换焦点，同批次的后续按键、预编辑和文本提交只发送给焦点所在窗口的视图。SDL 字符串在当前调用内复制。
3. 鼠标按下后，直到最后一个按键释放，拖动都归原视图。跨窗口拖动先换算屏幕原点，再得到视图内的逻辑坐标。失焦、隐藏、视图换代或进入独占游戏模式时解除捕获和焦点。编辑器 Play 期间保留网页操作，同时向游戏队列投递输入。
4. 路由器调用 `InputSink::post_input()`。HTML 适配器将输入送到服务队列，CEF UI 线程异步消费。预编辑空串取消组合，提交时替换预编辑内容。宿主按焦点和 `CaretChanged` 更新 SDL 输入区域，页面绘制预编辑文本，系统显示候选窗。

## 边界与所有权

- CEF UI 线程按批处理命令。视图创建前的积压同样分批处理。已激活的服务关闭时停止接收请求，先排空所有已接受的创建与关闭命令，再等待浏览器释放。
- 命令投递、事件读取和帧领取使用互斥保护的队列。每个视图最多积压 4096 条普通命令，包括等待浏览器创建的命令。同一视图相邻的几何、可见性或修饰键和按钮状态相同的移动更新可合并。按键、文本、焦点、鼠标离开和按钮事件保序。
- 队列满时为释放按键、释放鼠标、离开、取消捕获和取消组合预留 32 条容量。输入投递失败时路由器清除本地状态并请求失焦。即使预留容量用完，存活视图仍可接收最后的捕获取消与失焦命令。关闭命令有独立通路。
- `ViewId` 包含槽位和代次。关闭立即废止句柄，`Closed` 由后端关闭完成触发。页面发起的面板请求附带来源视图，旧代次不能命中新面板。
- 每个视图持有未合成的底图和弹层。单个消费者领取最新的完整 CPU 快照，像素从左上角起按预乘 alpha 的 BGRA 紧密排列，每行 `width * 4` 字节。最多同时借出三帧。三帧都在读取时保留最新脏图，归还任意一帧即唤醒补发，静态页面无需额外重绘。快照可跨越缩放、关闭与服务销毁保留。
- 默认允许 Chromium 内部使用 GPU 合成，最终图像仍通过 `OnPaint` 回到 CPU。设置 `CORONA_CEF_ACCELERATED_OSR=software` 关闭 GPU 合成。服务拒绝 `CORONA_CEF_ACCELERATED_OSR=1` 的共享纹理路径。
- 图像宽高来自实际绘制回调。原生纹理表按实际尺寸与目标尺寸决定复用、替换或拒绝，等待 GPU 最后一次使用完成后回收纹理。离屏绘制使用逻辑像素，屏幕定位单独提供物理原点和双轴比例。

## 回归验证

`HtmlSystemTests` 仅向真实引擎注册 HTML，检查没有 UI 和 DAG 时的页面输入、暂停模拟期间的 CPU 帧、引擎退出时仍存活的视图。在 Windows 上还会读取进程策略，确认系统启动后仍禁止创建子进程。

`HtmlSystemRollbackTests` 在同一槽位先后申请两代视图后模拟 UI 初始化失败，检查每一代只收到一次 `Closed`，且服务拒绝旧句柄和新建视图请求。

`HtmlSceneWaitTests` 在实际场景边界暂停时验证 `poll_host()` 和 SDL 输入。第二个页面按下鼠标时调用 `camera.create` 后立即绘制黄色帧，测试确认真实相机命令入队后才释放鼠标。场景恢复前必须收到绿色反馈帧，恢复后页面用返回的 ID 激活相机，并验证无效场景会异步报错，最后绘制蓝色帧。

在 Windows 或 Linux 启用 `BUILD_TESTING=ON`、`CORONA_ENABLE_CEF=ON` 后，即使 `CORONA_ENABLE_UI=OFF` 也可以构建 `corona_html_single_process_tests`。该测试只通过公开服务接口操作真实页面，不需要 SDL、ImGui 或 Vulkan。以下命令假定已在 `build/html-p3` 配置 RelWithDebInfo 构建。

```sh
cmake --build build/html-p3 --config RelWithDebInfo --target corona_html_single_process_tests
ctest --test-dir build/html-p3 -C RelWithDebInfo -R "^Html(SingleProcess|SingleProcessStop|DedicatedThread|CpuOutputPolicy|RejectChild)Tests$" --output-on-failure
```

`HtmlSingleProcessTests` 通过外部消息泵验证跨线程归还、静态页面补发、多视图、突发输入、视图代次、创建中关闭、积压命令排空和关停后的快照寿命。
`HtmlSingleProcessStopTests` 验证无视图时立即关停，`HtmlCpuOutputPolicyTests` 验证服务拒绝共享纹理配置。
`HtmlRejectChildTests` 验证宿主拒绝 Chromium 子进程参数。
`HtmlDedicatedThreadTests` 在 Windows 上让主线程阻塞等待，验证创建、点击、红转绿的 CPU 帧、宿主唤醒、关页和关闭返回，全程不调用宿主泵。
`CefLifecycleTests` 和 `CefEarlyCloseTests` 在 Windows 上分别验证两个浏览器正常关闭和其中一个在创建中关闭，检查 Renderer 状态和 `CefShutdown()` 返回。
`CefAsyncScriptTests` 在无 SDL 和 ImGui 的真实页面验证异步调用顺序、容量、错误、同一 URL 重载，以及原生操作尚未返回时关闭服务。
`HtmlServiceTests` 验证输入、帧所有权、队列容量、缩放及关闭重开。在 Windows 上临时暂停真实 CEF UI 线程，以确定性地验证队列上限。
`HtmlPanelBridgeTests` 测试 JS 面板意图和宿主事件。
`CefAppTests` 和 `CefPopupOverlayTests` 覆盖 CEF 配置、屏幕坐标、输入法定位和弹层合成。
原生目标的 `UiMultiSurfaceSmoke` 在 `CORONA_RUN_GPU_SMOKE=1` 时运行实际 GPU 多窗口测试。

`HtmlPanelContentTests` 用模拟服务验证面板路由、透明策略、唤醒确认、队列拒绝、帧引用传递和生命周期边界。

启用原生 UI 时，`InputRouterTests` 用仅实现 `InputSink` 的记录器验证输入顺序、跨窗口拖动、失焦、队列拒绝和代次切换。`ImGuiWorkspaceTests` 使用实际布局验证停靠区、标题栏和浮窗缩放边缘。两项都可以在关闭 CEF 时运行。

Windows 和 Linux 同时启用 UI 与 CEF 后，`HtmlSdlInputTests` 通过面板接口打开真实首页和相机面板，先检查红、蓝两种底色对应的路由，再向 SDL 队列注入点击、滚轮、按键、文本和两种预编辑提交序列。页面各自检查坐标和文本，成功后变绿，测试从面板接口读取 CPU 图像。测试无需 ImGui 或 Vulkan，不覆盖桌面输入法的候选窗交互。

```sh
cmake --build build/examples/relwithdebinfo --config RelWithDebInfo --target corona_input_router_tests corona_imgui_workspace_tests corona_html_panel_content_tests corona_html_sdl_input_tests
ctest --test-dir build/examples/relwithdebinfo -C RelWithDebInfo -R "^(InputRouter|ImGuiWorkspace|HtmlPanelContent|HtmlSdlInput)Tests$" --output-on-failure
```
