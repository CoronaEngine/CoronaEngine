# HTML 离屏服务

每个原生窗口可以没有页面，也可以绑定一个独立的离屏页面。页面内部的标签、面板布局和导航由前端处理。

- [WindowSystem](../../../src/host/ui/window_system.cpp) 负责 SDL 窗口、焦点、输入捕获、文本输入和系统消息。模块名 `corona::system::ui`、系统名 `UI`、`kSystemUi` 与 `pump_ui()` 保持兼容。
- [CEF 插件入口](../plugin_entry.cpp) 使用内部 C 服务表接收窗口和输入事件、提交图像及反馈。浏览器后端只处理本地页面和 CPU 图像队列。
- [HtmlSystem](../../../tests/systems/ui/adapter/html/html_system.cpp) 仅用于独立测试。测试通过 `corona::html` 接入真实的窗口和引擎系统。
- [OpticsSystem](../../../src/systems/optics/optics_system.cpp) 管理相机目标和视口，发布 Vision 渲染的场景图像及其 GPU 完成信号。
- [DisplaySystem](../../../src/systems/display/display_system.cpp) 独立订阅窗口与图层绑定，在 SystemsThread 上按图像描述合成和呈现。
- [Host](../../../src/host/host_modules.cpp) 选择前端入口、Editor 或 Player 的原生调用权限和 RPC 配置，注册所需系统。所有窗口共用这套应用策略，分别持有浏览器实例。

| CORONA_ENABLE_UI | CORONA_ENABLE_CEF | 构建结果 |
| --- | --- | --- |
| ON | ON | 窗口事件自动驱动页面绑定 |
| ON | OFF | 原生 UI，无浏览器依赖 |
| OFF | ON | 可构建浏览器插件和独立离屏测试，不自动创建窗口 |
| OFF | OFF | 无界面宿主 |

`CORONA_ENABLE_UI` 和 `CORONA_ENABLE_CEF` 独立配置，均默认开启。

## 运行时插件

编辑器和 Player 通过 [插件入口](../plugin_entry.cpp) 订阅 [通用呈现服务](../../../docs/host-plugins.md)。宿主不链接 HtmlSystem。以下直接注册方式用于独立 C++ 测试程序。

## 独立测试宿主

独立测试链接 `corona::html`，通过 [standalone.h](../../../tests/systems/ui/adapter/html/standalone.h) 调用 `initialize_for_process`，在创建线程之前设置进程策略和后台调度。正式插件由宿主先设置进程策略，插件入口只调用 `prepare_browser_for_host` 准备浏览器。

- `Corona::Html::HtmlSystem` 实现 `Kernel::ISystem`，注册名为 `HTML`。运行时通过 `kEngineSystemPresentation` 选择它，完整 C++ SDK 的对应位为 `Sdk::kSystemPresentation`。原来的系统位和默认场景配置保持不变。只提供场景的 SDK 不支持宿主系统。
- 进程入口调用 `Html::initialize_for_process` 后，用 `Html::create_html_service()` 创建服务，在引擎初始化前调用 `Html::register_engine_module(service, entry)`。传入入口文件会自动为窗口创建页面。省略入口时，宿主自行管理离屏视图。需要原生窗口时另行调用 `Systems::UI::register_engine_module()`。
- `SystemManager` 按优先级降序初始化。Display（100）先打开绑定队列，HTML（41）调用 `prepare()` 准备 CEF，WindowSystem（40）创建首窗并发布事件。启用的观察者均在首窗创建前完成订阅。页面脚本在系统启动后才运行。
- 所有系统初始化成功后，`start_all()` 等待 DAG 上的 Display 初始化完成，再调用 `HtmlSystem::start()`，由 `activate()` 唤醒 HTML 线程处理积压请求。若启动前回滚，每个已申请的视图只产生一次 `Closed`，HTML 线程直接关闭 CEF。独立使用 `HtmlService::start()` 时会一次完成准备和激活。
- HTML 不加入场景 DAG，也不提供原生呈现钩子。暂停模拟时浏览器仍可处理事件。Windows 上的 `HtmlThread` 拥有独立消息循环，`HtmlScheduler` 协调事件与定时等待。在其他平台，有原生 UI 时由 UI 路由事件后推进 CEF，无 UI 时由宿主在主线程执行 `engine.pump_ui()` 推进。
- 关闭窗口时停止输入，各观察者独立返回关闭回执。HTML 等待关联浏览器的 `Closed` 或 `Failed`，包括已经替换、仍在关闭中的旧浏览器。Display 释放交换链后确认。等待期间继续推进系统消息和回执，全部确认后才销毁原生父窗口。退出或启动回滚时，引擎也会关闭服务并等待 HTML 线程。

## 窗口与页面

1. [SdlWindowManager](../../../src/host/ui/sdl/sdl_window_manager.cpp) 按 `WindowKey{id, generation}` 发布创建、几何变化和关闭。原生句柄仅用于平台调用，句柄复用不会延续旧窗口的绑定。
2. `WindowSystem::create_window` 创建副窗，`close_window` 发起关闭。`HtmlSystem::view_for` 查询当前页面。`detach_page` 解绑并关闭页面，`attach_page` 按应用入口建立新页面，重复绑定同一个活动页不会增加视图。初始路由为透明的 `/MainPage`。
3. [窗口事件](../../../src/systems/common/window/window_events.h) 只在窗口所属线程分发。每次 SDL 等待前由观察者缩短等待上限并注册唤醒，每批输入之后推进服务和反馈。Windows 上先确认唤醒再领取事件，其他平台在主线程推进 CEF 消息循环。
4. [图层绑定](../../../src/systems/common/image/presentation_events.h) 携带窗口代次、槽位、绑定版本、源弱引用、顺序和放置策略。空源表示解绑。每窗有两个通用槽，默认相机使用第一槽，HTML 使用第二槽。Display 在窗口注册成功后应用每槽最高版本，仅在对应图像成功呈现时确认首帧。
5. 默认相机跟随主窗口。引擎内部可用 `OpticsSystem::set_camera_window(camera, key)` 指向副窗，传入空键解除绑定。关闭副窗后，迟到的相机命令无法重新绑定旧窗口。
6. 页面与相机可以独立存在。页面的 `PET_POPUP` 在 HTML 线程合入底图。相机截图和图像发布共用 Vision 的最终输出。窗口合成发生在此之后，因此相机截图不包含 HTML 页面。

## CPU 帧与图像读取

[ImageReader](../../../src/systems/common/image/image_reader.cpp) 在 DAG 线程领取图像源的独占读取权。没有 Display 时，独立宿主可通过 `acquire_frame_reader(view)` 或 `take_latest_frame(view)` 取得页面快照。窗口系统和宿主装配代码都不转发帧。

邮箱中每个视图只保留最新的完整 BGRA8 图像。遇到慢消费者会跳过中间帧，已经借出的不可变快照保持有效。每个视图最多同时持有三份快照，全部借出时暂缓发布，归还后补发最新画面。没有新增跨线程像素复制，CEF 绘制缓存、弹层合成和上传到 GPU 前的暂存仍有各自的内存开销。

## DAG 上的合成和呈现

- [SystemsThread](../../../src/kernel/system/systems_thread.cpp) 在自身线程执行 `dag_enter()`，创建透明回退图像和合成管线。初始化握手无需 SDL 窗口消息和首帧。初始化失败时，线程先执行 `dag_leave()` 再退出，系统管理器回滚已启动的内联系统。
- [DisplaySystem](../../../src/systems/display/display_system.cpp) 在场景 DAG 后执行一次。场景暂停时仍处理窗口命令、HTML 帧和呈现。场景更新失败时丢弃可能已被部分写入的场景图像，等 Optics 重新发布。整条 DAG 线程被阻塞时，呈现也会等待。
- 通用读取端领取最新帧并按实际绘制尺寸复用纹理。上传命令复制到暂存区后释放 CPU 快照。回执分别记录领取、上传和成功呈现的序号。窗口隐藏时保留最新帧，交换链暂时不可用时保留已上传的纹理以便重试。静态页面随新场景重新合成，避免重复上传。
- [合成着色器](../../../src/systems/display/shaders/composite.comp.glsl) 从 RGBA8_UNORM 纹理读取原始 BGRA 字节。CEF 在 sRGB 编码值上预乘，着色器交换红蓝通道，解预乘并转到线性空间，再重新预乘。透明像素直接返回零，缩放在预乘线性空间内插值。场景和前景在计算着色器中合成，sRGB 交换链由硬件编码，UNORM 交换链由着色器编码。
- 主线程先排队移除窗口，等待时继续处理系统窗口消息。Display 在 DAG 上释放呈现资源后完成移除回执，退出前排空剩余命令。尚未启动时取消初始化也能回收窗口。

## UI 帧追踪

启动程序前设置 `CORONA_UI_FRAME_TRACE=1`，把标准错误保存到文件。默认关闭。可在仓库根目录汇总单次运行的记录。

```powershell
python build_tools/scripts/summarize_ui_frames.py ui-frames.log
```

- `[UiFrame]` 记录输入入队、绘制、发布、DAG 领取、上传、成功呈现和 CPU 快照释放的时间点。使用视图、代次和序号关联发布后的事件。输入可能合并，呈现可能复用已有图像，两者都不能与单张快照强行一一对应。
- 汇总提供各阶段的事件次数、主机耗时分位数和存活快照峰值。`publish_to_present` 只统计同一快照第一次成功呈现，即使 CPU 快照已提前释放。同步写日志会影响耗时，数据无法反映实际屏幕显示时间。
- 需要按帧查看 Display 的准备、合成提交和呈现提交耗时时，可单独设置 `CORONA_DISPLAY_PROFILE=1`。这些耗时在 CPU 侧测量。

## 单进程运行

Editor、Player 和独立 HTML 宿主使用同一个 `create_html_service()` 工厂。CEF 内部线程、场景系统和引擎工作线程在同一个进程内运行，保留进程内 V8 反射桥。网页只能通过受管视图开窗，浏览器的 `window.open` 被拒绝，页面内下拉菜单等弹层仍正常合成。

主程序在插件初始化前启用禁止创建子进程的系统策略，独立 HTML 入口执行相同检查。策略无法建立或收到 Chromium 子进程参数时直接返回失败。正式宿主停用需要外部编译器的运行时热更新。单进程约束适用于单个应用实例，不限制用户另行启动其他实例。

### CEF 线程归属

Windows 上，主线程在服务准备阶段等待一条常驻 HTML 线程完成初始化。这条线程是 CEF 的 `TID_UI`，负责 `CefInitialize`、浏览器创建、输入派发、`CefDoMessageLoopWork`、`OnPaint`、CPU 弹层合成、发布、关页和 `CefShutdown`。JS 在进程内的 Renderer 线程执行。主线程暂停时，浏览器可以继续处理已经投递的命令和新绘制。主工作区的上传和呈现由 DAG 线程推进。主线程仍需采集 SDL 事件并处理系统窗口消息。

设置为 `--single-process`、`multi_threaded_message_loop=false`、`external_message_pump=true`。服务自己创建 HTML 线程。Windows x64 上的 CEF 143.0.14 在单进程下启用内建多线程循环时，即使已收到 `OnBeforeClose`，仍可在退出时触发 `cef.mojom.BrowserManager` 的序列检查。不要把初始化、消息泵与关闭拆到不同线程。

这是针对当前 Windows 构建的兼容方案。[CEF 143 的入口文档](https://cef-builds.spotifycdn.com/docs/143.0/cef__app_8h.html)要求应用主线程负责生命周期，[上游也不支持单进程模式](https://magpcss.org/ceforum/viewtopic.php?f=6&t=15854)。升级时需重新验证实际进程数、线程归属、V8、关页和关闭返回。其余平台沿用主线程外部消息泵。

## 宿主循环

- 桌面主循环用 `Engine::poll_host()` 处理退出信号和宿主步进。场景继续由 SystemsThread 推进，主循环不等待 DAG 边界。需要场景写入落地语义的 SDK 调用者继续使用 `tick()`。
- Windows 上有两个独立的等待点。主线程等待 SDL 输入、HTML 事件或下一次定时唤醒。HTML 线程等待命令、归还的帧、CEF 定时请求及 Win32 消息。正延迟替换上一个 CEF 定时请求，不能取消已排队的命令。等待上限采用 [CEF 外部消息泵示例](https://github.com/chromiumembedded/cef/blob/7499/tests/shared/browser/main_message_loop_external_pump.cc#L20-L22) 的 33 毫秒，较早的请求会立即唤醒线程。
- 主线程路由输入并领取事件。图像上传、合成和呈现由 DAG 线程完成。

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
4. 用 `post(id, command)` 投递输入、几何或可见性变更，用 `drain_events()` 读取事件。未绑定的视图可直接调用 `take_latest_frame(id)`。跨线程消费时，调用一次 `acquire_frame_reader(id)` 并将读取端移交给消费线程。通过 `peek_latest()` 查看待取元数据，`take_latest()` 领取当下最新快照，期间可能已有更新的绘制到达。
5. 调用 `close_view(id)` 关闭单个视图。退出时主线程持有服务并调用 `shutdown()`。释放浏览器引用、完成 `CefShutdown()` 并回收 HTML 线程后，宿主才能销毁父窗口。

主线程睡眠前调用 `prepare_wait(timeout, notify)`，以返回值为原生事件等待上限。`notify` 可由任何线程调用，只应投递唤醒事件。路由输入后调用 `pump()` 并读取输出。Windows 的 `pump()` 仅确认宿主唤醒，命令入队会直接唤醒 HTML 线程，`dispatch_pending()` 无需执行额外工作。其他平台仍由主线程调用 `pump()` 推进 CEF，绘制后可用 `dispatch_pending()` 派发布局变更。

### Windows 关闭顺序

1. 主线程停止接收命令，解除并等待已触发的宿主唤醒回调，通知 HTML 线程停止。
2. HTML 线程排空在途创建和关闭请求，继续推进消息循环，收到所有 `OnBeforeClose` 后释放浏览器侧引用。此时 Renderer 可能还持有页面。
3. 服务禁止新的桥接调用进入 CEF。Renderer 在 `OnContextReleased` 中释放 V8 上下文，在 `OnBrowserDestroyed` 返回后的下一轮任务中确认浏览器释放。跨域导航可能暂时存在同一 ID 的多个浏览器，所以按实例计数。
4. HTML 线程持续推进消息循环，直到 Renderer 浏览器计数及 V8 上下文数都归零，再处理最后的 UI 清理工作并调用 `CefShutdown()`。主线程等待 HTML 线程退出。任一端超过五秒未完成关闭时记录诊断并继续等待。

## SDL 输入路由

1. [WindowInputRouter](../../../src/host/ui/window_input.cpp) 从 SDL 事件取得窗口 ID，检查窗口状态和代次。点击立即切换焦点，同批次后续按键、预编辑和文本提交只交给焦点窗口。SDL 字符串在当前调用内复制。
2. 鼠标按下到最后一次抬起之间，捕获归原窗口。跨窗拖动根据屏幕原点和双轴比例换算为目标窗口内的逻辑坐标。失焦、隐藏和关闭会释放输入状态。
3. 插件校验页面和几何后，通过 `post_input()` 向对应视图投递输入。预编辑空串取消组合。`CaretChanged` 和 `CursorChanged` 作为通用反馈交给原生窗口，SDL 负责候选窗定位和光标。
4. 只有主窗口可投递游戏输入。Editor Play 期间同时保留页面输入，Player 游戏模式使用相对鼠标并独占主窗输入，菜单模式恢复页面交互。副窗保持独立输入。

## 边界与所有权

- CEF UI 线程按批处理命令。视图创建前的积压同样分批处理。已激活的服务关闭时停止接收请求，先排空所有已接受的创建与关闭命令，再等待浏览器释放。
- 命令投递、事件读取和帧领取使用互斥保护的队列。每个视图最多积压 4096 条普通命令，包括等待浏览器创建的命令。同一视图相邻的几何、可见性或修饰键和按钮状态相同的移动更新可合并。按键、文本、焦点、鼠标离开和按钮事件保序。
- 队列满时为释放按键、释放鼠标、离开、取消捕获和取消组合预留 32 条容量。输入投递失败时路由器清除本地状态并请求失焦。即使预留容量用完，存活视图仍可接收最后的捕获取消与失焦命令。关闭命令有独立通路。
- `ViewId` 包含槽位和代次。关闭立即废止句柄，`Closed` 由后端关闭完成触发。旧代次不能命中新视图。
- 每个视图持有未合成的底图和弹层。单个消费者领取最新的完整 CPU 快照，像素从左上角起按预乘 alpha 的 BGRA 紧密排列，每行 `width * 4` 字节。最多同时借出三帧。三帧都在读取时保留最新脏图，归还任意一帧即唤醒补发，静态页面无需额外重绘。快照可跨越缩放、关闭与服务销毁保留。
- 每个视图只有一个最新帧槽。同一时刻只允许一个独占读取端。读取端生效期间，再次申请和独立宿主的 `HtmlService::take_latest_frame(id)` 都会返回空值。读取端析构或 `reset()` 后可重新申请，取帧即移出槽内引用。
- 默认允许 Chromium 内部使用 GPU 合成，最终图像仍通过 `OnPaint` 回到 CPU。设置 `CORONA_CEF_ACCELERATED_OSR=software` 关闭 GPU 合成。服务拒绝 `CORONA_CEF_ACCELERATED_OSR=1` 的共享纹理路径。
- 图像宽高来自实际绘制回调。上传纹理由图像读取端持有，再次写入前等待上一轮合成读取完成。离屏绘制使用逻辑像素，屏幕定位单独提供物理原点和双轴比例。

## 回归验证

`VisionWindowRoutingTests` 验证主窗默认路由、副窗显式路由、视口和窗口代次。`VisionWindowOutputTests` 用模拟的窗口事件驱动真实 Vision 和 GPU 读取，检查相机截图与发布图像的像素一致性、调整尺寸时绑定不变，以及解绑后的离屏截图。

`UiMultiSurfaceSmoke-layer-matrix` 在两种输出编码下检查 CPU 与 GPU 两层的四种组合。`UiMultiSurfaceSmoke-layer-lifecycle` 覆盖绑定替换、清空和首帧回执。

[基线工具](../../../tests/integration/display_baseline.py) 可重复采集纯场景、纯页面、混合与呈现缓存四个场景。用 `--reference` 对照像素、CPU 图像上传次数、产生新输出回执的合成步数和成功呈现次数。工具按窗口选取一个图层统计呈现，在该步结束时记录主机时间。旧基线统计 Vulkan 呈现尝试次数，需要先省略 `--reference` 重新采集。

`HtmlSystemTests` 仅向真实引擎注册 HTML，检查没有 UI 和 DAG 时的页面输入、暂停模拟期间的 CPU 帧、引擎退出时仍存活的视图。在 Windows 上还会读取进程策略，确认系统启动后仍禁止创建子进程。

`HtmlSystemRollbackTests` 在同一槽位先后申请两代视图后模拟 UI 初始化失败，检查每一代只收到一次 `Closed`，且服务拒绝旧句柄和新建视图请求。

`HtmlSceneWaitTests` 在实际场景边界暂停时验证 `poll_host()` 和独立服务输入。第二个页面按下鼠标时调用 `camera.create` 后立即绘制黄色帧，测试确认真实相机命令入队后才释放鼠标。场景恢复前必须收到绿色反馈帧，恢复后页面用返回的 ID 激活相机，并验证无效场景会异步报错，最后绘制蓝色帧。

在 Windows 或 Linux 启用 `BUILD_TESTING=ON`、`CORONA_ENABLE_CEF=ON` 后，即使 `CORONA_ENABLE_UI=OFF` 也可以构建 `corona_html_single_process_tests`。该测试只通过公开服务接口操作真实页面，不需要 SDL 或 Vulkan。以下命令假定已在 `build/html-p3` 配置 RelWithDebInfo 构建。

```sh
cmake --build build/html-p3 --config RelWithDebInfo --target corona_html_single_process_tests
ctest --test-dir build/html-p3 -C RelWithDebInfo -R "^Html(SingleProcess|SingleProcessStop|DedicatedThread|CpuOutputPolicy|RejectChild)Tests$" --output-on-failure
```

`HtmlSingleProcessTests` 通过外部消息泵验证跨线程归还、静态页面补发、多视图、突发输入、视图代次、创建中关闭、积压命令排空和关停后的快照寿命。
`HtmlSingleProcessStopTests` 验证无视图时立即关停，`HtmlCpuOutputPolicyTests` 验证服务拒绝共享纹理配置。
`HtmlRejectChildTests` 验证宿主拒绝 Chromium 子进程参数。
`HtmlDedicatedThreadTests` 在 Windows 上让主线程阻塞等待，验证创建、点击、红转绿的 CPU 帧、宿主唤醒、关页和关闭返回，全程不调用宿主泵。
`CefLifecycleTests` 和 `CefEarlyCloseTests` 在 Windows 上分别验证两个浏览器正常关闭和其中一个在创建中关闭，检查 Renderer 状态和 `CefShutdown()` 返回。
`CefAsyncScriptTests` 在无 SDL 的真实页面验证异步调用顺序、容量、错误、同一 URL 重载，以及原生操作尚未返回时关闭服务。`CefConcurrentViewsTests` 在两页并发调用时关闭第一页并创建替换页，验证迟到的回复不会进入其他文档。
`CpuFrameMailboxTests` 验证跨线程最新帧覆盖、独占读取、单槽回收、旧代次失效和关闭后的引用寿命。`WindowBindingsTests` 验证事件乱序、绑定版本与窗口代次。
`HtmlServiceTests` 验证输入、帧所有权、队列容量、缩放及关闭重开，也覆盖独占读取端停顿时的新帧覆盖与补发。在 Windows 上临时暂停真实 CEF UI 线程，以确定性地验证队列上限。
Windows 上设置 `CORONA_RUN_GPU_SMOKE=1` 后，`HtmlDagFrameTests` 和 `HtmlDagSceneTests` 分别检查纯 HTML 和带场景的运行时。只处理原生窗口消息即可看到首帧和暂停场景后的重绘，随后检查静态去重、尺寸变化、同尺寸恢复和重复关闭。`HtmlDagCancelStartTests` 检查尚未启动 DAG 时的回滚。`UiMultiSurfaceSmoke-cpu-html` 回读真实 GPU 合成结果，验证透明、彩色半透明、缩放边缘、场景失败与恢复。
`HtmlPanelBridgeTests` 验证 JS 文件选择 API、移除原生面板 API 和宿主事件。
`CefAppTests` 和 `CefPopupOverlayTests` 覆盖 CEF 配置、屏幕坐标、输入法定位和弹层合成。
原生目标的 `UiMultiSurfaceSmoke` 在 `CORONA_RUN_GPU_SMOKE=1` 时运行实际 GPU 多窗口测试。

`WindowInputTests` 验证键盘与 IME 转换。`WindowOnlyTests` 在无浏览器和 Display 的情况下验证两个窗口的输入、捕获、突发文本和关闭等待。`DisplayOnlyTests` 仅启动 Display 并检查主机泵状态。

`HtmlDagTwoWindowsTests` 在两个真实窗口上验证独立呈现、调整尺寸、暂停、替换页面和创建中关闭。`HtmlWindowInputTests` 与 `HtmlPlayerInputTests` 检查无 Display 时的输入及玩法切换。`HtmlSdlInputTests` 分别注入点击、滚轮、按键、文本和两种 IME 提交序列，页面逐项检查后变绿。测试从各自的独占读取端核对像素，不覆盖操作系统候选窗的手工交互。

```sh
cmake --build build/examples/relwithdebinfo --config RelWithDebInfo --target corona_window_input_tests corona_window_events_tests corona_html_sdl_input_tests
CORONA_RUN_GPU_SMOKE=1 ctest --test-dir build/examples/relwithdebinfo -C RelWithDebInfo -R "^(WindowInput|WindowOnly|HtmlSdlInput)Tests$" --output-on-failure
```
