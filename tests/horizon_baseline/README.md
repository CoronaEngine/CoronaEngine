# Horizon 离屏对照测试

本目录是独立 CMake 消费者。在同一台机器、同一显卡和驱动上，用相同的 Slang 2026.11 编译器分别测试旧版与候选版 Horizon 安装包。需要 Python 3.11 以上、CMake 4、Ninja 和支持 Vulkan 1.4 的设备。测试使用 Python 标准库，无需引擎主构建。

在已配置 MSVC 的 PowerShell 中，从引擎根目录运行。先将环境变量 HORIZON_OLD、HORIZON_NEW 设为两个包的安装前缀，SLANGC 设为上述版本的 slangc.exe 绝对路径。

~~~powershell
$old = "$PWD/.workspace/baseline/old"
$new = "$PWD/.workspace/baseline/new"
cmake -S tests/horizon_baseline -B $old -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$env:HORIZON_OLD" "-DSLANGC=$env:SLANGC"
cmake --build $old --target horizon_baseline --parallel 2
ctest --test-dir $old --output-on-failure

cmake -S tests/horizon_baseline -B $new -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$env:HORIZON_NEW" "-DSLANGC=$env:SLANGC" "-DBASELINE_REFERENCE=$old/results"
cmake --build $new --target horizon_baseline --parallel 2
ctest --test-dir $new --output-on-failure
~~~

## 覆盖范围

测试用 127 × 73 的固定画布和 3 × 3 的 sRGB 纹理检查非整工作组边缘。测试顶点着色器通过两版共有的索引绘制接口向引擎 UI 片元着色器传递 UV 和颜色。半透明混合、裁剪和透明清屏之后，依次运行引擎的立体 UI 校正、Optics 原位合成、两种 Display 输出编码，以及 Optics 截图打包。Display 使用缩放视口，背景先逐个采样点解码再插值。

每个构建目录的 results 子目录包含输入、六份 GPU 原始回读、八位 PNG 预览和 metrics.json。PNG 直接展示通道值，保留各阶段自身的编码。使用原始数据比对精度。

- 每个通道对照独立 CPU 计算值。五个 RGBA16F 阶段的最大绝对误差不得超过 0.003。RGBA8 截图允许一个量化单位。数据截断、非有限值和超差均使测试失败。
- 指定 BASELINE_REFERENCE 时，另要求六个阶段的 GPU 回读与参考目录逐字节相同。更换驱动、GPU 或编译器时应重新生成两组结果。
- first_frame_ms 从进入测试主程序计到首帧等待结束，包含文件读取和 GPU 初始化。frames.csv 记录每帧主机侧录制、提交及等待的时间。median_submit_wait_ms 取一次预热后五次命令重放的中位数，包含背景上传和截图打包，排除后续文件导出。cpu_reference_ms 记录 Python 生成参考图的时间。上述时间均为主机计时。
- frame_submissions 和 frame_waits 只统计六次帧重放，排除初始化上传和结果导出。output_bytes 为六份原始输出的有效字节数，不包含显存对齐填充。

本测试不运行 Helicon 的顶点拉取、相机跟随投影、完整引擎的跨队列回执或窗口呈现。这些路径仍需各自的集成验证。
