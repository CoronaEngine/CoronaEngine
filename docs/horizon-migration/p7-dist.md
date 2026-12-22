# P7 · Windows Editor 与 Player 分发回放

## 环境与输入

Windows x64 Release、MSVC 19.52、CEF ON、Slang 2026.11、RTX 2080、驱动 581.80。两版使用 P0 的 `tests/fixtures/wolf_demo`。引擎加载两个 FBX 角色、纹理和动作脚本。旧项目仅用于复制，保存与控制器写入分别限定在 Editor 工作副本和 Player 临时用户目录中。

- P0 引擎 `cdcb84afff040a623df7515bf29eb5d57289e341`，Horizon `9ae453efe2b2e126f3d38756819adb7fa8ce4c6c`。使用已封存的 `.workspace/p0/rollback/editor` 与 `player`。历史包生成时采用的修正见 [install_rollback.py](../../tests/horizon_baseline/install_rollback.py)。
- P7 的 Horizon 为 `63af937ff815ddebc8933dfe803271f3a3bedbeb`。从 examples-release 的 CPack ZIP 解压两套独立目录。每个包核查清单的所有文件长度与 SHA-256，包括主程序、GPU 运行库、Slang 内置文件、CEF、Python 与 Vision 插件。每一版的两个包必须具有相同的引擎版本、主程序及 GPU 运行库哈希。
- 每次从单独的空工作目录启动，PATH 仅含 Windows 与 System32，清除继承的 Python、Conda、Corona、Vision 和 Vulkan 环境变量，独立设置 CEF、存档、用户和临时目录。无项目参数的 `--game` 必须退出 1 并给出缺参诊断。此检查仅验证动态依赖启动，下面另行运行场景回放。

## 构建与部署

`package-editor`、`package-editor-sfx` 在生成本地 Python C 桥时依赖当前构建树的 `corona_python_bridge`，取消扫描其他构建目录并按时间挑选 DLL 的行为。可显式传入 `-DCORONA_EDITOR_PYTHON_BRIDGE_FILE=<绝对路径>/corona_python_bridge.dll`。关闭 `CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE` 时不随包携带桥，动态 SDK 模式下默认使用 SDK 自己的 C ABI。Player 的导出流程不依赖该桥。新增测试覆盖了本地桥、缺失、禁用、动态 SDK 及显式覆盖。

在开发者 PowerShell 中执行以下命令。每次为回放选择新输出目录。已有 P0 包在只读工作树中，无需重新安装。

```powershell
cmake --preset examples-release
cmake --build --preset examples-release --parallel 3 --target package-editor package-player
.venv/Scripts/python.exe -B -m pytest build_tools/tests/test_runtime_install.py build_tools/tests/test_export_game.py tests/tools/test_wolf_demo.py -q

$src = "C:/ce-hz-base"
$old = "$src/.workspace/p0/rollback"
$pkg = "$PWD/build/examples/release/dist"
$test = "tests/horizon_baseline/replay_packages.py"
$out = "$PWD/.workspace/p7/replay"
.venv/Scripts/python.exe -B $test --project "$src/tests/fixtures/wolf_demo" --editor "$old/editor" --player "$old/player" --out "$out/before"
.venv/Scripts/python.exe -B $test --project "$src/tests/fixtures/wolf_demo" --editor "$pkg/CoronaEngine-Editor-0.5.0-win64.zip" --player "$pkg/CoronaEngine-Player-0.5.0-win64.zip" --out "$out/after" --reference "$out/before"
```

`--stage-only` 仅执行部署、清单、版本和缺参检查。完整检查需要 Windows 图形桌面。脚本的输入应为可信本机构建制品与原始 WolfDemo。测试在自己的副本中运行 [CEF 测试脚本](../../tests/horizon_baseline/package_probe.js)，只调用引擎已有的桥接接口。

## 回放方法

- **Editor**。核验原始前端文件后，在临时解压副本中用 CEF 测试页代替交互式文件选择器，测试结束恢复原文件。通过正式 `project.open`、`ui.load`、`ui.save` 信号检查手写 HUD 覆盖保护，再在副本内显式保存 UI。保存项目，关闭后重新打开并加载 UI，检查记录的 HTML 哈希和屏幕名。随后请求场景截图，关闭项目并通过引擎退出。该项覆盖 CEF、桥、Python 服务和项目持久化，不覆盖原版 Vue 面板的鼠标操作。
- **Player**。向复制的 HUD 附加自动化回调，复用原页面的请求队列。将项目文件设为只读，记录哈希，运行 `--game`。检查游戏与控制器启动、菜单打开、存档、读档、返回游戏、截图与 `game.quit`，复核所有项目文件保持不变。引擎日志、用户存档和截图独立保存。
- 两种模式均检查 ReSTIR DI 原生路径、PNG、帧计时文件和正常退出。交互镜头、动画和资源到达顺序随运行变化，这些截图只作整包渲染检查。P0 首次加载时，启动后约 2.5 秒发出的截图请求曾在着色器编译期间返回 `Internal`。脚本保留原 SDK 时限，记录失败并允许最多六次请求。最后一次仍失败则整个测试失败。复测使用同一检查逻辑。

## 现场排查

所有下列路径均相对于迁移工作树的 `.workspace/p7/dist/`。安装和回放的阶段性结果保存在 `stage.json` 及每个角色的 `stdout.log`、`probe.json`、`p7.png` 和 `p7-timings.csv` 中。采集期间有其他构建和部分测试运行，耗时与截图中的镜头姿态不能作为定量性能或逐像素质量基准。

1. 先在 P0 封存包副本中运行。清单验收在 `p0-packages/stage.json`，最终夹具结果在 `old/editor-run/` 与 `old/player-run/`。探索时的首次截图未等到场景准备结束，见 `old/player-1/stdout.log`。该次截图失败后主程序仍正常退出。保留此记录，另用最终夹具在已缓存目录复跑。
2. `1dc3f1d4` 的 Player 通过，Editor 在首次新建视图、保存项目并立即重新打开时，ReSTIR 首次准备与第二次 `scene.create` 重叠。默认设置下连续两次从空目录安装，分别在 10,008 和 10,009 ms 报 `DAG_UNRESPONSIVE`，见 `new/editor-run/stdout.log` 与 `cold-editor2/editor-run/stdout.log`。复用首个目录的缓存后通过，见 `new/editor-2/`。另一次全新安装仅在该进程内通过 `CORONA_ECS_STRUCTURAL_NO_PROGRESS_MS=120000` 做诊断对照，约 31 秒后第二次打开完成且图像、存盘和退出均成功，见 `cold-editor3/editor-run/`。
3. `3c2ee09a` 将额外等待限制到有新视图准备的当前 tick，新视图准备的无进展预算为 120 秒，普通 tick 为 10 秒，显式配置优先。在新目录中以默认环境回放同一组信号，未设置上述覆盖。

## 版本与制品

正式回放使用 `3c2ee09a15852da4e7f78c996fe31140b632375b` 的引擎和打包实现，Horizon 与上文一致。清单标记为 `3c2ee09a-dirty`。配置开始时的改动只有 `tests/horizon_baseline/replay_packages.py`、`tests/vision_baseline/README.md` 和 `tests/vision_baseline/capture.cpp`，未改变主程序内容。配置记录、构建和压缩日志保存在 `package3.log`。代码页为 Windows 936，CMake 4.0.3 的 ZIP 使用本机代码页存储未标记 UTF-8 的中文说明和启动脚本。解压器按 Windows 本机编码识别这类条目，已确认解压出的中文文件名。其他代码页上的旧式 ZIP 解压行为尚未验证。

| 制品 | P0 清单文件数 | P7 清单文件数 | P0 清单字节数 | P7 清单字节数 | P7 ZIP 字节数 |
|---|---:|---:|---:|---:|---:|
| Editor | 4,010 | 4,010 | 800,151,692 | 791,144,194 | 325,667,199 |
| Player | 3,899 | 3,899 | 780,968,765 | 775,085,491 | 319,200,268 |

两份 ZIP 均不携带开发机的磁盘着色器缓存、散装 SPIR-V 或前端 `node_modules`。包内的 `corona_python_bridge.dll` 与该次构建的 DLL 哈希一致。独立 Python 进程检查 C ABI 版本为 1，调用前引擎未初始化。打包、导出和 WolfDemo 的 14 项 Python 测试通过。

## 回放结果

两份 P7 ZIP 位于 `build/examples/release/dist/`。SHA-256 如下。

| 文件 | SHA-256 |
|---|---|
| `CoronaEngine-Editor-0.5.0-win64.zip` | `cb72889490174f23f0d154c2a2389a32be368e3b632e881e40db8630023f737b` |
| `CoronaEngine-Player-0.5.0-win64.zip` | `da4215e8b559b45b76ce6a5f131e02b3d1a93cb436725a612fd9ed9f5744bc00` |

下表中的 P0 和 P7 回放均正常退出。六次 P7 回放与 P0 对应角色的项目和存档逐文件校验一致。Editor 使用相同的 14 个源文件，保存后 20 个文件的相对路径与 SHA-256 一致。Player 的 14 个项目文件在运行前后保持不变，外置 `save.json` 与 P0 逐字节相同。各次 PNG 均为 1536 × 832，最终冷启动截图中能看到两个角色。动画姿态与视角有差异，未比较像素。

| 版本与角色 | 截图重试次数 | Mechanics 命中 / 未命中 | 其他 SPIR-V 未命中 | 记录目录 |
|---|---:|---:|---:|---|
| P0 Editor 复跑 | 0 | 不适用 | 0 | `old/editor-run/` |
| P0 Player 复跑 | 0 | 不适用 | 0 | `old/player-run/` |
| P7 Editor 空缓存 | 0 | 34 / 0 | 23 | `final/editor-run/` |
| P7 Player 空缓存 | 1 | 34 / 0 | 23 | `final/player-run/` |
| P7 Editor 二次启动 | 0 | 34 / 0 | 0 | `final/editor-2/` |
| P7 Player 二次启动 | 0 | 34 / 0 | 0 | `final/player-2/` |
| P7 Editor 单独复验，重新解压 | 0 | 34 / 0 | 23 | `single/editor-run/` |
| P7 Player 单独复验，重新解压 | 0 | 34 / 0 | 23 | `single/player-run/` |

结束所有构建、长时间运行及性能采集后，再用同一批 ZIP 从新目录执行完整脚本，见 `single/stage.json` 和各自的 `probe.json`。两份清单、旧项目、存档比对均通过，两个角色均首次截图成功。没有清空系统驱动缓存，单次额外复验无法排除首次编译受负载和驱动状态影响的风险。

P0 未记录同名的 Mechanics 内核。P0 探索性冷启动日志 `old/editor-1/stdout.log` 和 `old/player-1/stdout.log` 各记录了 22 次 SPIR-V 未命中。P0 Player 的该次截图失败，故仅用这两份日志核对缓存活动。

P7 清单、冷启动与复跑日志分别在 `final/stage.json`、`replayfinal.log` 和 `replayhot.log`。复跑以相同的已解压程序、全新的工作目录和项目副本调用 `replay()`。空缓存仅指包内首次启动前没有 `.cache-horizon-edsl`，未清理系统级驱动缓存。首次启动后每份解压目录中均有 57 个 SPIR-V 文件。并行日志按内核标识匹配，每次识别出 34 个不同的 Mechanics 内核。

- 冷启动时 Editor 的第二次 `project.open` 与紧随其后的 `ui.load` 相隔约 33 秒，已经越过旧的 10 秒等待上限。未出现 `DAG_UNRESPONSIVE`。这项改动解决了等待期间的误报，首次渲染准备仍可能很慢。
- 冷启动的 Player 仍有一次早期截图失败，约在请求 35 秒后收到 `Internal`，测试脚本再次发出请求后成功。产品的 [Scene::request_screenshot](../../src/sdk/scene.cpp#L1475) 在入队前设置 30 秒截止时间。[Optics 离线渲染循环](../../src/systems/optics/optics_system.cpp#L2783) 每个子帧开始前会检查截止时间，过期时将结果置为失败。[Scene::screenshot_state](../../src/sdk/scene.cpp#L1529) 把失败统一映射为 `Internal`，现有日志不足以唯一确认失败原因。截图时限与 ECS 等待上限相互独立。自动重试仅存在于测试脚本，产品调用方仍可能收到失败。
- 清单校验适用于新解压的制品。用 Python `zipfile.extractall()` 解压时，源文件的修改时间变为解压时刻。包内 Python 解释器在首次启动后重写了 Editor 的 98 个和 Player 的 68 个 `python-runtime` 字节码缓存文件，例如 `__future__.cpython-314.pyc` 的时间戳随源文件变化。其余清单文件均保持不变。以已启动过的目录再次执行安装验收时，严格哈希校验会拒绝变更的缓存，见 `replayfinalhot.log`。P0 目录复制保留修改时间，未出现此变化。

## 回滚演练边界

回滚时先退出运行中的进程，保留现有项目和用户存档副本，再将 P0 封存的整套 Editor、Player 复制到独立可写目录并校验清单。用迁移前备份的原始项目副本执行上面的 P0 回放。避免在已运行的安装目录覆盖 DLL 或混用不同版本的着色器缓存。本轮验证了旧版封存制品可单独运行、两版输出相同的项目与存档文件，以及新版在空缓存和二次启动下的行为。未测试实际用户项目、只读安装目录、跨平台包或 SFX 自解压流程。
