# CoronaEngine

## 环境要求

当前支持 **Windows x64** 与 **Linux x64**：两类平台均可构建并打包 SDK、编辑器、Player Runtime 和游戏项目。
完整引擎运行仍要求支持 Vulkan 1.4 的显卡驱动；Linux 图形会话还需要可用的 X11 或 Wayland。

| 工具 | 要求 |
| --- | --- |
| Git | 系统前置要求，构建不会代装。首次获取本仓库源码也需要 Git 或其他下载方式 |
| CPython | 支持启用 GIL 的 CPython 3.10 及以上 3.x 版本，需要开发头文件和链接库。引擎按选中的次版本编译并打包对应运行时。自动查找不到支持的解释器时，构建会下载锁定的发行包 |
| CMake | 4.0 或更高版本，与 Horizon 的最低要求一致 |
| Ninja | 工程使用 Ninja Multi-Config。由 pip 安装进 `.venv`，也可复用 PATH 中可用的 Ninja |
| Visual Studio 或 Build Tools | 安装“使用 C++ 的桌面开发”、MSVC x64/x86 工具集与 Windows SDK |
| Vulkan 开发组件 | Vulkan-Headers、Vulkan Loader、Volk、VMA 为 `third_party/` 下的 Git submodule，Slang 为固定版本二进制 SDK；默认构建无需安装 Vulkan SDK |

Linux x64 需要 GCC 13+（或支持 C++20 的 Clang）、CMake 4.0+、Ninja，以及 X11/Wayland、
PulseAudio/ALSA 等开发包；请使用 `-DCORONA_PYTHON=<python3>` 指定带开发头文件和共享库的
CPython 3.10+（推荐 3.12+；也可使用 CMake 自动补全的固定版本 Python）。

## 开发工具环境

CMake Configure 会在仓库根目录创建或复用 `.venv`（可用 `CORONA_VENV` 指定其他位置），
并在其中安装 `build_tools/requirements-build.txt` 锁定的构建依赖。
首次配置可用 `-DCORONA_PYTHON=<解释器路径>` 指定版本。自动选择时，Windows 先尝试 `py -3`，
随后各平台依次尝试 PATH 上的 `python3`、`python` 和 CMake 能找到的其他受支持解释器。
如果本机查找失败，构建会下载并校验锁定的 python-build-standalone 发行包（当前为 CPython 3.13.18），
解压到 `.workspace/cache/tools/python/<版本>/`，再用它创建虚拟环境。
该发行包包含开发头文件和链接库，覆盖 Windows x64、Linux x86_64 和 macOS arm64/x86_64。
离线配置可用 `CORONA_MANAGED_PYTHON_DIR` 指向已解压发行包的父目录（其下应有 `python/`）。

后续配置复用该虚拟环境。切换 Python 次版本时，可用 `CORONA_VENV` 指向单独的虚拟环境，再重新配置并编译。
分别发布多个次版本的产物时，可用 `-B` 为每个版本指定独立的构建目录。
`.venv` 已加入 `.gitignore`。

`dev.py` 启动时会把 `.venv` 的脚本目录放到 `PATH` 最前，因此其中的 `ninja`
对自身及子进程都可见，无需先激活环境：直接运行
`python build_tools/dev.py ...`（用 `.venv` 的解释器）即可。
版本与 `requirements-build.txt` 完全一致的配置不会调用 pip，因此离线也能重复 Configure；
只有钉版变化或环境损坏时才联网安装。

构建不写用户或系统的环境变量：`dev.py` 只调整自身进程的环境。
`PATH` 会把 `.venv` 的脚本目录放在最前；CEF、Slang 与 Windows FFmpeg 的固定版本二进制
SDK 会自动下载并解压到 `.workspace/cache/dependencies/`（校验 SHA-256），下载沿用机器
已有的代理环境（`HTTP_PROXY`/`HTTPS_PROXY`），因此重新 Configure 不需要改任何全局配置。

宿主机不允许仓库内的程序写仓库外的缓存时（安全软件按"程序所在目录"限制时会出现），
把 venv 与 Node.js 放到仓库外，并在 git 忽略的 `build_tools/cmake/corona_local.cmake` 里
记录这两个路径（模板见同目录的 `corona_local.cmake.example`）。CMake 会自动包含该文件，
命令行 `-D` 仍然优先。不要为此修改系统或用户环境变量。

Git 不作为构建产物提供：首次调用 Git 前会检查 `git --version`，复用 PATH 中可用的 Git，
缺失或无法运行时给出安装指引并终止。该检查覆盖 CMake bootstrap 和直接运行 `dev.py`
的构建、同步及状态命令；`clean` 不需要 Git。

Ninja 在编译前检查：优先复用当前构建目录缓存、`PATH` 或 `.venv` 中能通过
`ninja --version` 检查的程序，否则用 `python -m pip install ninja` 安装到 `.venv`。
路径随构建环境传回外层 CMake，不修改系统 PATH。CMake 在 `project()` 前修复失效的 Ninja 缓存；
`build-fast` 遇到失效缓存时先重新配置再构建。`status`、源码同步和 `clean` 不安装 Ninja。

Vulkan Headers 与 Loader 使用匹配的 `1.4.350` 版本，均来自 `third_party/` 下的 submodule。
Ocarina 显式链接构建出的 `Vulkan::Loader`；Windows 构建将 `vulkan-1.dll` 部署到后端及可执行文件目录，
并在复制 CEF 后重新部署，避免被 CEF 自带版本覆盖。运行渲染器仍需支持所需 Vulkan 功能的 GPU 驱动。
Vulkan SDK 的验证层和调试工具可按需安装。ReBLUR 使用仓库内的 CPU 调度器和 Ocarina C++ EDSL 内核，无需外部降噪 SDK、DLL 或 NVRHI。

项目已移除 Conan。所有源码依赖均以 Git submodule 管理：`Horizon/` 和 `CoronaEditor/`
位于引擎根目录；其余第三方依赖位于单独的 `third_party/` 目录下，不与 Horizon、CoronaEditor 混放。
CEF、Slang 与 Windows FFmpeg 上游只提供预编译二进制发布包，由
`build_tools/binary_dependencies.py` 按固定 URL 与 SHA-256 下载到 `.workspace/cache/dependencies/`。
子模块的精确提交由主仓库的 gitlink 固定，仓库地址、路径与浅克隆设置记录在 `.gitmodules` 中。

首次克隆可使用 `git clone --recurse-submodules --shallow-submodules <仓库地址>`；
若已克隆主仓库，可运行 `git submodule update --init --recursive --depth 1`。
CMake bootstrap 及 `build_tools/dev.py install/configure/build/build-fast/rebuild/update`
也会以 `--depth 1` 初始化或更新全部子模块到 gitlink 记录的提交，并递归初始化它们自身的子模块。
`.gitmodules` 中的 `shallow = true` 让直接执行 `git submodule update --init` 时同样浅克隆新子模块。
更新子模块版本时，在子模块中检出目标提交，再在主仓库暂存并提交新的 gitlink：
`git add Horizon CoronaEditor third_party`。

子模块更新由普通 Git checkout 保护：不冲突的修改及未跟踪文件会保留，不因工作区有修改就直接报错；
切换会覆盖本地修改或更新失败时会终止构建，不会退回使用其他版本继续编译。
`python build_tools/dev.py horizon-sync` 或 `editor-sync` 可单独更新对应子模块。
构建不再维护额外的 Python 提交锁文件，也不查询远端分支是否领先；`.gitmodules` 与 gitlink 是唯一基准。
每次 Ninja 构建检查 `.gitmodules`、`build_tools/git_submodules.py`、`build_tools/binary_dependencies.py`
以及主仓库与全部子模块的 Git HEAD、当前分支引用及 packed-refs 是否变化，并检测这些元数据文件的出现和删除。变化时自动重新配置，
在读取依赖项目的 CMake 规则前按 gitlink 更新子模块，再刷新依赖和继续本次构建；默认构建及指定 target
均适用。未变化时不重复运行 Python 检查或重新配置。不生成额外的版本标记文件；Git 路径由 Git 自身解析，
兼容普通克隆及 linked worktree。

Python 依赖检查使用 `CoronaEditor/editor/requirements.txt`；构建时将资源部署为
可执行目录下的 `assets/` 和 `CabbageEditor/`，并自动构建前端。关闭编辑器构建仍准备该仓库，
因为它也提供共享资源。子模块更新通过进程锁保护，多个 preset 共用同一副本。
锁文件位于 `build/.locks/submodules.lock`，进程退出即释放锁。
`clean` 清理构建产物时保留 `build/.locks/`；`rebuild` 只清理当前目标族和配置的构建目录。
Python 层使用固定的 PyTorch/torchvision CPU wheels，不需要 CUDA。缺包或版本不符时，pip 按完整
`requirements.txt` 安装；安装或复检失败会终止配置。
启用编辑器时，CMake 使用项目 Python 自动检查 Node.js **22.19.0** 和 npm；
缺失或版本不符时，下载 Node 官方发行包（SHA-256 与 `nodejs.org/SHASUMS256.txt` 校验）到
`.workspace/cache/tools/node/`，校验失败会重试并最终终止。无法访问外网时，可自行解压官方发行包并用
`-DCORONA_NODE_DIR=<解压目录>` 指定，跳过下载。
前端构建使用检查得到的绝对路径，无需手动激活环境，也不依赖系统 Node.js 或仓库内的副本。
`node_modules` 仍保留在前端构建目录中。关闭 `BUILD_CORONA_EDITOR` 时不检查或安装 Node.js。

VS Code / CMake Tools

使用 VS Code 的 CMake Tools 时，在设置中将 <code>CMake: Use VS Developer Environment</code> 设为 <code>always</code>，或加入用户设置：

~~~json
"cmake.useVsDeveloperEnvironment": "always"
~~~

否则 CMake Tools 单独启动的进程可能没有 MSVC 和 Windows SDK 环境，常见表现为 <code>fatal error C1083</code> 或找不到 <code>stddef.h</code> 等标准头文件。

## 通过 CMake preset 构建

使用 CMake Tools选择目标族 preset，例如 <code>core-debug</code>、<code>examples-debug</code>、<code>tests-debug</code>、<code>vision-debug</code> 或 <code>vision-tests-debug</code>，再执行 Configure 和 Build。

```powershell
cmake --preset examples-relwithdebinfo
cmake --build --preset examples-relwithdebinfo --target corona_engine
```

也可以通过开发脚本依次准备依赖、配置和编译：

```powershell
.venv\Scripts\python build_tools\dev.py build corona_engine
```

## 命令行与无窗口测试

在运行目录中执行以下命令。Linux 和 macOS 使用对应的宿主可执行文件名。可用参数以当前构建的 `--help` 为准。

```powershell
.\corona_engine.exe --help
.\corona_engine.exe --version
.\corona_engine.exe --headless --frames 120
.\corona_engine.exe --smoke-test --frames 3
```

`--headless`（别名 `--background`）默认执行一次 SDK tick。指定 `--frames` 或 `--smoke-test` 会自动启用无窗口模式。
原生测试只启动几何和力学系统，跳过 CEF、UI 和动态插件，不依赖 Python。底层计算仍可能使用 GPU。
`--frames` 统计宿主调用 `Engine::tick` 的次数，不代表渲染帧数。
`--smoke-test` 另外创建临时场景和物体，写入并核对变换，再删除物体并检查数量。不会打开或保存项目。

编辑器构建还提供以下入口。

```powershell
.\corona_engine.exe --api-schema
.\corona_engine.exe --python-expr "import CoronaEngine as ce; print(ce.engine.state().version)"
.\corona_engine.exe --python ".\check_scene.py"
.\corona_engine.exe --project ".\CoronaProjects\MyProject" --mcp-port 8765
.\corona_engine.exe --mcp-status
```

- `--api-schema` 输出编辑器可见的场景反射 JSON，要求构建包含 UI 和 CEF，不启动界面。
- `--python` 和 `--python-expr` 使用内嵌 Python 插件执行可信代码，运行完毕自动退出。可通过 `import CoronaEngine as ce` 调用反射接口。此模式不会启动编辑器、存档 RPC 或 MCP。脚本自行控制执行时长，不能与 `--frames` 或 `--smoke-test` 合用。
- `--project` 打开带有 `project.json` 的编辑器存档。`--game DIR` 保留原有游戏启动语义。
- `--mcp` 随编辑器启用 HTTP MCP，默认地址为 `http://127.0.0.1:8765/mcp`。`--mcp-port` 隐含 `--mcp`。从另一终端运行 `--mcp-status` 可查询本用户的实例，返回仅含 PID、传输方式、地址的 JSON 数组。查询读取本地发布记录并过滤已退出进程，不主动连接服务，也不验证服务身份。Windows 记录目录为 `%LOCALAPPDATA%\CoronaEngine\mcp\instances`。

用户目录不可写时，服务改用可执行文件旁的 `logs/mcp`，此时请用同一运行目录中的程序查询。

批处理返回码为 `0` 成功、`1` 运行或脚本失败、`2` 参数无效。可在仓库根目录运行
`python tests/tools/engine_cli_smoke.py <可执行文件路径> --editor` 验证编辑器发行目录。仅检查原生命令时省略 `--editor`。

## 渲染分辨率与插帧

默认按相机的目标分辨率逐帧渲染，关闭超分和插帧。可以通过相机的 `super_resolution` 和
`frame_generation` 分别开启这两项功能，也可以在启动前设置 `CORONA_VISION_MOB_FGSR=1` 为所有普通视图同时开启。
超分开启时按一半宽高渲染。插帧仅用于非累积模式的实时窗口，截图和累积渲染不插帧。
这些开关不改变降噪设置，也不影响 SSAT 和光场视图。

ReBLUR 的独立计算内核默认使用最多 4 个线程并行编译，包含调用线程。
可设置 `CORONA_KERNEL_COMPILE_WORKERS=1` 进行串行对照，或指定 2 到 8 个线程。
线程数受硬件并发度限制。这一设置只控制编译，不改变 GPU 通道的执行顺序。
设置 `CORONA_DISPLAY_FIRST_FRAME=1` 后，日志会记录每次图层绑定变更后的首次呈现。
编辑器场景使用 `layer=0`，界面使用 `layer=1`。

## 标准材质预编译

构建编辑器后，在支持 Vulkan 光追的机器上执行一次以下命令。工作目录必须是运行目录之外的新目录，
用于保存临时编辑器副本、合成场景和诊断日志。该步骤会启动编辑器并在首帧后退出。

```powershell
.\.venv\Scripts\python.exe build_tools/scripts/precompile_standard_shaders.py build/examples/relwithdebinfo/src/RelWithDebInfo --work .workspace/bake-standard
```

将生成的 `precompiled/` 目录与编辑器一起分发。预编译使用合成场景和默认 ReSTIR DI + GI、
ReLAX 配置，不依赖用户的场景和缓存。更新渲染代码或编译配置后应重新生成。
Horizon 先查本地缓存，再按相同的内容键读取包中的 SPIR-V。缺失的程序仍由 Slang 编译。
在默认的拓扑分派模式下，LightSampler 从 GPU 表读取光源组偏移、环境光索引和采样概率。
ReSTIR DI 以运行时参数传递采样条目数（发光三角形、方向光和可选的环境光），
单独存储环境光在 DI 表中的索引。同一光源拓扑内增减面光源或改变发光网格的三角形数
可复用同一组着色器。光源类型、发光节点图、环境采样路径、单双面分支、实例分派模式以及
积分器设置仍可能产生不同的程序。复用 SPIR-V 时仍需上传场景数据并建立相应的 GPU 资源。

默认对支持的 Principled 表面材质固定生成六条分派路径，分别处理不透明非金属、双面纯金属、
纯透射、部分透射、含清漆或混合金属的不透明表面，以及完整材质图。前五条路径仅用于参数全为
常量或只有底色为单张贴图的情况，按确切的权重裁掉无效波瓣。动态权重、法线图、Sheen 等
走完整路径。所有路径一起预编译，空缺的路径只保留类型，不绑定几何。更换受支持的材质图
只需更新实例和图指令。超出指令集或寄存器容量的图可能需要特化，参与介质不做路径补齐。
可用 `CORONA_STANDARD_MATERIALS=0` 关闭程序化材质和路径补齐，恢复逐图特化。
设置 `OC_DISABLE_PRECOMPILED_SHADERS=1` 可以独立关闭预编译包读取。

在同时支持 Vulkan RayQuery、Ray Tracing Pipeline 和 Pipeline Library 的设备上，设置
`VISION_PT_CALLABLE=1` 可在普通表面 PT 和 ReSTIR GI 两条 PT 采样路径中启用 RayGen，
保留逐像素循环和内联求交。默认使用原有的计算路径，避免在部分设备上增加稳态帧时。
预编译脚本在支持的设备上同时生成两种 ReSTIR GI 采样程序。

当前独立的 Callable 使用一个 float4 作为输入输出，负责 Principled GGX 各向异性和清漆粗糙度到
微表面参数的转换。材质节点解释器、波瓣组合、采样和 PDF 仍在调用端生成。修改这些算法
仍可能使多个 Kernel 失效。查看 `task Slang compile` 可区分 `callable__` 和 `kernel__` 的编译。
`RT library reuse` 记录设备库复用情况，`RT library link compile_required` 记录 Vulkan 的链接检查结果，
其中 `unknown` 表示设备不支持该检查。

## 渲染 Kernel 并行编译

ReSTIR 和 ReLAX 在场景线程上构建计算图，按资源就绪顺序分批编译独立的 Kernel。每批任务完成后再使用编译结果。
默认每批最多使用 4 个线程（含调用线程），可通过 `VISION_MATERIAL_WORKERS=1` 恢复同步串行，
或指定 2 到 8 个线程。实际并行度受 CPU 线程数和就绪任务数限制。

## 运行日志

默认情况下，`corona_engine` 控制台显示启动与退出通知、警告和错误。
渲染器编译、缓存等详细信息仍写入 `logs/*_corona.log`，游戏模式使用用户数据目录下的 `logs`。

如需排查性能问题，启动前设置 `CORONA_VERBOSE_LOGS=1`，即可在控制台查看详细日志，并启用 UI、系统线程和几何扫描的周期统计。
只需诊断模型加载时，可单独设置 `CORONA_GEOMETRY_DIAG_PROFILE=1`。这些开关不影响卡顿告警和节点失败报告。

## 打包（CMake / CPack 与游戏导出）

编辑器、SDK 和 Player Runtime 三个引擎产品都由 CMake install 规则和 CPack 生成；Python 只负责
configure 之前的环境准备。游戏包则由 `build_tools/export_game.py` 把已构建的 Player Runtime
与经过校验的工程数据组合起来，不复制原始构建目录，也不重新编译引擎。编译时请限制并发，例如
`--parallel 12`；下面的 `package-*` 目标依赖对应的编译目标。

### 编辑器发行包

```powershell
cmake --preset examples-release
cmake --build --preset examples-release --parallel 12 --target corona_engine
cmake --build --preset examples-release --parallel 12 --target package-editor       # ZIP
cmake --build --preset examples-release --parallel 12 --target package-editor-sfx   # 7-Zip SFX 安装器
```

| 目标 | 产物（`build/examples/release/dist/`） |
| --- | --- |
| `package-editor` | `CoronaEngine-Editor-0.5.0-<平台>.zip`（内容在压缩包根目录；Windows `win64`，Linux `linux-x64`） |
| `package-editor-sfx` | Windows：`CoronaEngine-Editor-0.5.0-win64-Setup.exe`（Linux 不提供 SFX 目标） |

- `package-editor` 用 CPack 打包 install 组件 `corona-editor`；`package-editor-sfx` 运行
  `build_tools/cmake/corona_editor_sfx.cmake`，调用 7-Zip 生成 SFX 并自检。
  7-Zip 默认在 `C:/Program Files/7-Zip`，可用 `-DCORONA_SEVEN_ZIP_DIR=<目录>` 指定；该目标仅 Windows。
- 选文件规则与旧打包保持一致：白名单、CEF 语言包裁剪、PDB/ILK/导入库/日志排除，并生成
  `VERSION.txt`、`README-运行说明.txt`、启动脚本（Windows 为 `启动 Corona Engine.cmd`，Linux 为
  `启动 Corona Engine.sh`）和 `manifest.json`。
  `CabbageEditor/Frontend/node_modules` 只用于构建前端，不进入发行包（运行时读取 `Frontend/dist`）。
- Linux 包会把引擎、原生模块、Horizon/Slang 运行库与 CEF 运行库一起安装到包根目录，并把 RUNPATH
  重写为 `$ORIGIN`；CEF/ANGLE 所需的 `libvulkan.so.1` 也随包发布。因此解压后无需设置
  `LD_LIBRARY_PATH`；`manifest.json` 的 `platform` 为 `linux-x64`。
- 选项：`CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES=ON` 保留全部 CEF 语言包；
  `CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE=ON`（默认）在找到同配置的 `corona_python_bridge.dll` 时随包发布。

### SDK 包与 find_package

```powershell
cmake --preset examples-release -DCORONA_SDK_SHARED=ON
cmake --build --preset examples-release --parallel 12 --target corona_sdk
cmake --build --preset examples-release --parallel 12 --target package-sdk
```

产物是 `build/examples/release/dist/corona-sdk-0.5.0-<平台>.zip`（Windows `win64`，Linux `linux-x64`），解压后的目录就是一个 CMake prefix
（`bin/`、`include/`、`lib/`）。消费方只需要：

```cmake
find_package(corona-sdk CONFIG REQUIRED)
target_link_libraries(app PRIVATE corona::sdk)
```

用 `-DCMAKE_PREFIX_PATH=<解压目录>` 指向它；也可以直接安装：
`cmake --install build/examples/release --config Release --component corona-sdk --prefix <prefix>`。

- 只有 `CORONA_SDK_SHARED=ON`（推荐用于发布）的 SDK 包是自包含的：`corona_sdk.dll` 带场景运行时，
  `bin/` 带齐运行时 DLL 与 `slang/` 内建模块，部署时将 `bin/` 的全部内容复制到可执行文件所在目录，保留 `slang/` 子目录。
- Linux 共享 SDK 在 `lib/libcorona_sdk.so`，`bin/` 带齐所有运行时 `.so` 与 `slang/` 内建模块；
  `libcorona_sdk.so` 使用 `$ORIGIN/../bin` RUNPATH，同目录运行库使用 `$ORIGIN`，无需额外设置
  `LD_LIBRARY_PATH`。在 ELF 平台上，`CORONA_SDK_SHARED=ON` 会自动开启 `CMAKE_POSITION_INDEPENDENT_CODE`。
- 共享 SDK 包只安装纯 C ABI 头 `include/CoronaEngineC.h`（`ce_*` 符号）、导入库和共享库，供外部原生宿主和
  FFI 直接使用；共享 `corona_sdk.dll` 只导出 `ce_*` 符号，不安装 `CoronaEngine.h` 或 `ktm` 头。
  仓库的公开 `include/` 目录也只保留这一个 C ABI 头；C++ SDK 头位于 `src/sdk/CoronaEngine.h`，只在树内使用。
  接口、句柄和缓冲区的所有权规则见头文件注释；完整的 C++ 方法到 C ABI 覆盖表和接口契约见
  [docs/c-abi-reference.md](docs/c-abi-reference.md)，也随共享包安装到 `share/doc/corona-sdk/`。
  当前 C ABI 覆盖引擎生命周期、场景、Actor、相机和模型，以及 Actor 力学/移动/IK/矩阵/材质与外观/动画、
  场景环境/音频/截图/触发器、相机视图/投影/视觉设置和场景查询接口。
  C ABI 实现只随共享 `corona_sdk.dll` 提供，静态 SDK 不承诺 C ABI。
- 默认的 `CORONA_SDK_SHARED=OFF` 是树内静态 C++ SDK 形态，安装结果只含 `CoronaEngineC.h` 和一个静态归档；
  C++ SDK 头 `src/sdk/CoronaEngine.h` 不随包安装。静态归档不含引擎对象闭包，不能独立链接；
  `package-sdk` 目标也只在该选项为 ON 时存在。
- 安装组件为 `corona-sdk`（PDB 单独为 `corona-sdk-symbols`）；`corona::sdk_full` 是树内完整宿主形态，
  不随 SDK 包发布。

### Player Runtime 与游戏导出

Player Runtime 是给游戏导出消费的运行时产品，不包含编辑器前端、编辑器 Python 服务、MCP 工具或
Node 依赖。它由 `corona-player` 安装组件生成，并通过 `package-player` 打成 ZIP：

```powershell
cmake --preset examples-release
cmake --build --preset examples-release --parallel 12 --target package-player
```

产物是 `build/examples/release/dist/CoronaEngine-Player-0.5.0-<平台>.zip`（Windows `win64`，Linux `linux-x64`）。
Linux 包使用 `corona_engine`（无 `.exe` 后缀），`runtime-manifest.json` 的 `platform` 为 `linux-x64`，
可执行文件与共享库使用 `$ORIGIN` 相对 RUNPATH。运行时 Python 文件由
`build_tools/packaging/player/python-files.txt` 显式列出，避免重新引入编辑器模块。

游戏导出接收 Player Runtime 的 ZIP 或解压目录，以及一个 v2 工程：

```powershell
.venv\Scripts\python build_tools/export_game.py `
  --project tests/fixtures/wolf_demo `
  --runtime build/examples/release/dist/CoronaEngine-Player-0.5.0-win64.zip `
  --out dist/WolfDemo-1.0.0-win64 --version 1.0.0 --zip
```

- 导出前会解析工程的全部场景、校验 `game.json` 和资源，并检查 `ui/index.html`；工程必须有
  `project.json`，`ui/` 存在时必须有入口页面。
- 导出只复制显式白名单：`project.json`、可选的 `game.json`、`scenes/`、`assets/`、`blueprints/`
  和 `ui/`。`.git`、缓存、源码和其他开发文件不会进入游戏包。
- 导出的清单是 `game.manifest.json`，记录游戏版本、引擎版本、启动场景和工程文件哈希；包内同时
  带 Player Runtime 的 `runtime-manifest.json`。Windows 启动脚本 `启动游戏.cmd` 使用
  `corona_engine.exe --game game`；Linux 启动脚本 `启动游戏.sh` 使用 `corona_engine --game game`
  并保留引擎、共享库与启动脚本的可执行权限：

```bash
.venv/bin/python build_tools/export_game.py \
  --project tests/fixtures/wolf_demo \
  --runtime build/examples/release/dist/CoronaEngine-Player-0.5.0-linux-x64.zip \
  --out dist/WolfDemo-1.0.0-linux-x64 --version 1.0.0 --zip
```

  `export_game.py` 会校验 Runtime 的 `platform` 与当前主机一致：
  Windows 期望 `windows-x64`，Linux x64 期望 `linux-x64`，macOS 期望 `macos-arm64`/`macos-x64`。
- 游戏 UI 直接读取 `game/ui/index.html`；没有工程 UI 时回退到运行时自带的空白壳页面。游戏模式
  不会替换或修改部署目录里的编辑器页面。
- 存档和日志写入用户数据目录，Windows 默认为
  `%LOCALAPPDATA%\CoronaEngine\Games\<项目 ID>\`，`CORONA_GAME_USER_DIR` 可覆盖这个位置。因此
  游戏包可以放在只读目录中运行。
- 若输出目录已存在，导出器会拒绝覆盖；需要重新导出时先移走旧目录或换一个 `--out`。

## 构建系统目录

根目录的 `CMakeLists.txt` 保留工具链初始化和 `project()`，其余顶层规则位于
`build_tools/cmake/corona_project.cmake`；根 `CMakePresets.json` 引用 `build_tools/CMakePresets.json`。
公共 CMake 模块、构建辅助脚本及测试统一放在 `build_tools/`；依赖源码 submodule 位于 `third_party/`。
各模块自身的 `CMakeLists.txt` 继续与源码放在一起。

`build_tools/cmake/corona_third_party.cmake` 把 `third_party/` 下的依赖接入引擎，
`build_tools/horizon_package.py` 会在依赖准备阶段把 `Horizon/` 构建并安装为独立的
CMake 包（位于 `.workspace/horizon-package/<配置>/prefix`），随后
`build_tools/cmake/corona_horizon_workspace.cmake` 只通过
`find_package(Horizon CONFIG REQUIRED)` 消费其命名空间目标（如 `Horizon::Horizon`、
`Horizon::ocarina-native`、`Horizon::logging`），不再把 Horizon 以
`add_subdirectory()` 嵌入父工程。Horizon 包内部使用私有 `Horizon::vendor::*` 目标。
二进制 SDK 的版本、URL 与 SHA-256 记录在 `build_tools/binary_dependencies.py`。

构建结果位于 `build/<目标族>/<配置>/`，源码子模块位于根目录的
`Horizon/`、`CoronaEditor/` 和 `third_party/`。从旧目录布局更新后，先执行一次 Configure 或
`build_tools/dev.py configure`，刷新生成文件中的脚本路径，再使用 `build-fast`。

构建工具测试使用开发环境运行：

```powershell
.venv\Scripts\python -m pytest build_tools/tests
```

引擎核心测试统一放在根目录 `tests/`，按模块组织；目录约定和运行方式见 [测试说明](tests/README.md)。

## 本地文件与临时目录

根目录保留源码、项目配置和正式工具入口。构建产物放在 `build/`；CLion 使用
`cmake-build-relwithdebinfo/`。`Horizon/`、`CoronaEditor/` 和 `third_party/` 是 Git submodule 源码目录。

临时文件统一放在已被 Git 忽略的 `.workspace/`，不要再在根目录新建缓存、日志或实验目录：

| 路径 | 用途 |
| --- | --- |
| `.workspace/tmp/<任务>/` | 一次性脚本和验证输出 |
| `.workspace/experiments/<任务>/` | 实验及性能对比资料 |
| `.workspace/cache/` | 可再生缓存；pytest 缓存位于其下的 `pytest/` |
| `.workspace/cache/dependencies/` | 自动下载并校验 SHA-256 的固定版本二进制 SDK（CEF、Slang、FFmpeg） |
| `.workspace/cache/tools/` | 本地下载的工具 |
| `.workspace/downloads/` | 下载资料 |
| `.workspace/notes/` | 本地计划和交接笔记 |
| `.workspace/archive/` | 需要保留的旧资料和录制结果 |

可复用脚本放入 [`tests/tools/`](tests/tools/README.md)，构建专用脚本放入 `build_tools/`。Mitsuba 下载入口为
`tests/tools/download_mitsuba_scenes.cmd`，默认下载到 `.workspace/downloads/mitsuba/`。
旧版批量出图脚本 `tests/tools/render_mitsuba_scenes.py` 与当前前端不兼容，详见[工具说明](tests/tools/README.md)。
运行引擎时以可执行文件目录为工作目录，避免运行时缓存散落到仓库根目录。
