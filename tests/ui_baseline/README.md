# CEF 离屏与双窗口 UI 像素基线

Windows 专用探针。它向原引擎构建附加一个可执行目标，复用同一份 CEF、ImGui、UI、GPU 和 ECS 实现。可从另一个工作树加载 attach.cmake。

在配置好工具链的 PowerShell 中，从待测引擎根目录运行。将环境变量 CORONA_NEXT_ROOT 设为含有探针的迁移工作树根目录。如果已有项目配置钩子，在同一钩子中包含本目录的 attach.cmake。

~~~powershell
$probe = "$env:CORONA_NEXT_ROOT/tests/ui_baseline"
cmake --preset examples-release -DBUILD_TESTING=ON -DCORONA_ENABLE_CEF=ON "-DCMAKE_PROJECT_CoronaEngine_INCLUDE=$probe/attach.cmake"
cmake --build --preset examples-release --target corona_ui_baseline --parallel 2
$env:CORONA_CEF_ACCELERATED_OSR = "gpu"
$exe = Get-ChildItem build/examples/release -Filter corona_ui_baseline.exe -Recurse | Select-Object -First 1
& $exe.FullName "$PWD/.workspace/cef-baseline"
~~~

该进程使用独立 CEF 缓存，两个隐藏的 SDL 原生窗口分别承载红、蓝标记的透明文档。文档只使用本地内联 HTML。探针从 BrowserManager 等待实际 OnPaint，再上传 BGRA 纹理，通过 ImGui 的图像和文字绘制命令提交 VulkanBackend。第一组逻辑和渲染尺寸均为 223 × 103，第二组让 CEF 重排为 259 × 117，并以 518 × 234 渲染。这里的 2 倍缩放是逻辑到帧缓冲的缩放。

每组保存 CEF 原始 BGRA8 和 UI 发布时的 RGBA16F。消费者读取发布令牌，等待生产者提交，再将回读完成回执写回图像。程序校验透明背景、半透明 CEF 字形、ImGui 字形以及 CEF 区域每个像素的 BGRA 采样、线性转换和源 Alpha 混合，输出 metrics.json 和进程退出码。截图发生在 Display 合成前，交换链由 UiMultiSurfaceSmoke 另行覆盖。

对照两版时请使用不同输出目录、同一 CEF 模式和字体。先比较同名 .bgra8 文件，再比较 .rgba16f，以便区分 CEF 栅格化与 UI 渲染差异。环境变量设为 software 可验证 CPU 栅格化的 OnPaint 路径。值 1 会切换到共享纹理回调，本探针仅覆盖 OnPaint。
