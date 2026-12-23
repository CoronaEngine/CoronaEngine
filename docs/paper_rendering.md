# Mob-FGSR 与 Hillaire 大气渲染

在 Windows x64 的 CoronaEngine 中独立实现两篇论文的主要算法。两者都使用 Horizon 的 Vulkan 计算队列和 Slang 着色器。独立演示与引擎使用同一个 GPU 库。根工程中 `CORONA_PAPER_RENDERING` 默认关闭。普通引擎宿主在启动进程前显式设置运行选项。专用 SDK 样例预设桌面天空和 ISR。

## 从这里开始

在已经有 CoronaEngine 开发环境的仓库根目录打开 PowerShell。脚本使用现有的 MSVC、Ninja、Slang 和 Horizon 包。不会运行依赖引导、更新子模块或调用 Git 网络命令。

```powershell
# 只构建 GPU 演示，运行自测和两篇论文的图像对照
powershell.exe -NoProfile -File .\tools\paper_rendering\run.ps1

# 还要验证引擎的相机、G-buffer、ReBLUR、PT、ReSTIR、真实 SDK 截图
powershell.exe -NoProfile -File .\tools\paper_rendering\run.ps1 -Engine -Mode Demo

# 完整实验，增加 720p 和 1080p 序列、GPU 时间戳和 CPU 路径追踪参考
powershell.exe -NoProfile -File .\tools\paper_rendering\run.ps1 -Engine -Mode All

# 额外加入长序列和动态对照，耗时较长
powershell.exe -NoProfile -File .\tools\paper_rendering\run.ps1 -Engine -Mode All -IncludeLong -IncludeVideo

# 用已有构建快速验证，无需重新编译
powershell.exe -NoProfile -File .\tools\paper_rendering\run.ps1 -UseBinary -Mode Test
```

- 默认结果保存在 `build/paper-results`。打开 `report.html` 拖动分界线。也可以指定 `-OutputDir`，建议每次正式评估使用新目录，避免把旧测量混入新报告。
- `-Mode` 还可选 `Sky`、`Mob`、`Benchmark`、`Evaluate`、`Long`、`Video`。脚本优先使用仓库的 `.venv/Scripts/python.exe` 生成离线页。单独打包用 `python tools/paper_rendering/report.py build/paper-results`，只需要 Python 标准库。
- `-Mode Video` 生成 12 秒运动对照和 8 秒日落，使用本机已有的 FFmpeg、H.264 编码器、drawtext 和微软雅黑。临时 RGB 文件约需 1.5 GB。`-Mode Long` 单独跑长序列，耗时约二十分钟，实际取决于设备。两者可在演示之后指定同一个输出目录，脚本会重新打包报告。
- `-Jobs` 默认为 3，同时控制构建并行度和慢速 CPU 参考的线程数。`-Samples` 默认为 262144。完整参考需要比普通演示更多时间，首次创建 Vision 着色器缓存也较慢。
- 使用 CMake 4、C++20、64 位 CPython、支持本机 Horizon 包的 Vulkan 设备及驱动。该包会跳过 Vulkan 1.3 的适配器。无需 CUDA。只有训练和参数校准需要 PyTorch 与 NumPy。
- 快速路径直接配置 `src/vision/paper_rendering` 到 `build/paper-lab`。默认查找 `.workspace/horizon-package/relwithdebinfo/prefix` 与 `.workspace/cache/dependencies/slang/2026.11/windows-x86_64/bin/slangc.exe`，也可以给 CMake 指定 `CORONA_HORIZON_PACKAGE_DIR` 和 `PAPER_SLANGC`。
- `-Engine` 复用既有 `build/examples/relwithdebinfo/generators/dev_build_environment.cmake`，本次进程内设置 `CORONA_DEV_BOOTSTRAP_ACTIVE`，单独配置 `build/paper-repro`、`RelWithDebInfo`、`BUILD_TESTING=ON`、`BUILD_CORONA_EDITOR=OFF`、`CORONA_PAPER_RENDERING=ON`。这里不负责首次供应依赖。全新检出需要先按仓库文档准备匹配的 SDK 与构建环境。
- 此分支只包含源码、测试、说明和本地训练的 64 KiB 权重。编译器输出、模型、图像和测量表留在本地构建目录。

## 在 Vision 中启用

在启动引擎的同一 PowerShell 会话中配置。切换配置后重启进程，防止使用不同设置编译的 G-buffer 内核和历史帧混用。

```powershell
$env:CORONA_HILLAIRE = 'pc'
$env:CORONA_MOB_FGSR = 'isr'
Push-Location .\build\paper-repro\src\RelWithDebInfo
try {
    # 用公开 Scene SDK 生成几何体、移动相机和 1920×1080 截图
    .\corona_paper_scene.exe .\paper-capture
    # 如果需要正常启动窗口宿主，在这个目录运行 .\corona_engine.exe
} finally {
    Pop-Location
}
```

| 变量 | 取值 | 效果 |
| --- | --- | --- |
| `CORONA_HILLAIRE` | `pc`、`1` | 桌面档多次散射、程序天空光照与空气透视 |
| 同上 | `mobile` | 表 2 的低分辨率天空与空气透视 |
| 同上 | `single` | 关闭多次散射的对照 |
| `CORONA_MOB_FGSR` | `i`、`e` | 原尺寸插值或外推 |
| 同上 | `sr` | 长宽各减半渲染，再恢复原始输出尺寸 |
| 同上 | `isr`、`esr` | 2× 超分和插值或外推 |
| `CORONA_MOB_EQ2` | `literal` | 有有效历史时使用论文式 2 的样本数分母 |
| `CORONA_PAPER_CAMERA_SEQUENCE` | CSV 路径 | 指定离线捕获的逐帧位姿，参见 SDK 样例生成的 `sdk/poses.csv` |

清除环境变量即可恢复默认路径。各功能可单独启用。使用 `Remove-Item Env:CORONA_HILLAIRE,Env:CORONA_MOB_FGSR,Env:CORONA_MOB_EQ2 -ErrorAction SilentlyContinue` 只清除当前进程中的选项。脚本会恢复其修改的环境。SDK 样例只在自身进程中设置轨迹。它以米为单位生成球体、金属环、石柱、台座与 5 道山脊，远裁剪面为 32 km。相机在 8 帧中平移 0.28 m。截图是最后两帧间的插值图。若首次编译导致 SDK 的 30 秒请求超时，样例在该请求结束后重试一次，并校验 PNG 尺寸和 8 条位姿记录。

### 一帧的流向

1. [相机适配器](../src/systems/optics/vision/vision_camera_adapter.cpp) 保持原投影和比例。偶数尺寸下，SR 系列使用宽高各一半的输入。奇数尺寸回退到原尺寸，避免边缘少一列或少一行。SSAT 不经过此路径。
2. [FrameBuffer](../src/vision/base/sensor/frame_buffer.cpp) 从主光线交点获取线性距离，并利用已有的上一帧相机和表面位置输出像素运动。天空只计旋转。原降噪器的运动与深度差缓冲保持独立。PT 在 2× 超分模式使用整帧一致的四相位采样，其他模式保留原采样抖动，ReSTIR DI 按引擎要求保留中心采样。
3. [天空烘焙](../src/vision/base/illumination/atmospheric_sky.h) 为 Vision 的环境采样生成无太阳圆盘的 512 × 256 全景，直射太阳单独保留。已有自定义环境或禁用程序天空时，不替换其背景。
4. [逐相机处理](../src/systems/optics/vision/vision_paper_pass.h) 在去噪后、色调映射前读取线性图和引导数据，先合成空气透视，再记录真实帧并生成目标图。每个相机和渲染模式独立持有资源，分辨率、视场角、投影反转、积分器重置、明显切镜会丢弃历史。
5. [显示桥](../src/systems/optics/vision/vision_zero_copy_bridge.cpp) 和 [渲染循环](../src/systems/optics/optics_system.cpp) 直接传递 GPU 缓冲。交互窗口有足够历史且未累积、无截图请求时，I/ISR 先显示中间 B 帧，再显示 I₁，有半帧插值等待。E/ESR 先显示 I₁ 再显示外推 P 帧。第二次发布不重复积分。离线请求按指定次数渲染，并在最后输出所选算法结果。这里没有通过交换链实测显示帧率。

## Mob-FGSR

GPU 代码见 [mob_fgsr.slang](../src/vision/paper_rendering/mob_fgsr.slang)，资源管理和命令顺序见 [rendering.cpp](../src/vision/paper_rendering/rendering.cpp)。像素中心为整数坐标，所有运动向量使用输入像素单位。列向右、行向下为正。

| 论文位置 | 实现与约定 |
| --- | --- |
| §3.3、图 3、补充材料式 1 和 2 | 由当前表面回到 `p₀ = p₁ − m₁` 读取上一次位移。令 `t = α` 或 `1 + α`，从当前点出发的位移为 `(t−1)m₁ + 0.5t(t−1)(m₁−m₀)`。没有有效的上一段位移或深度冲突时回退到匀速。 |
| §3.3 | 先原子取最近深度，再原子选择相等深度中序号最小的来源。使用两次 32 位操作，确定性地解决颜色和深度竞争。3 × 3 邻域中检查 2 × 2 连通块，细缝使用近层位移平均。 |
| §3.4、式 1 | 在两端按反向映射取样。深度差大时选较远的背景。同一深度且亮度接近时选时间较近的输入，正中时取 I₀。亮度差大时按时间混合。外推只读当前颜色。 |
| §3.5、图 6 | 2× SR 在上一张超分图上按 4 × 4 邻域和 32 × 32 子像素相位查表。重投影深度不符时拒绝历史，明暗突变时按当前邻域颜色范围裁剪。当前帧以 1 个低分辨率像素为半径，权重为 `1 − b·d`。 |
| 低延迟生成 | ISR 用上一次 SR 和当前低分辨率图。ESR 只从当前 SR 取色。所有 B 帧和 P 帧都不会写回真实帧历史。同一组输入可多次调用 `generate()` 选择不同的 α。 |

- 论文参数取 TD = 0.0028、TB = 0.13、a = 0.34、b = 0.81。引擎的度量深度 d 先映射为 `d / (d + depth_scale)`，默认尺度 1 m，未命中取 1。这一映射和线性 Rec.709 亮度是本实现的选择。
- 式 2 原文用样本数作分母。实测相邻两帧均为 0.5 的平场在测试位置得到约 0.411198。默认用权重和归一化，结果为 0.5。`MobOptions::literal_eq2` 和环境变量均保留原式。首帧或无有效历史时使用归一化的当前帧。
- 空洞通常沿用当前帧匀速估计。额外的背景保护可通过 `MobOptions::guard_holes=false` 关闭。引擎使用 HDR 线性输入，为抑制太阳盘附近的滤波振铃，当 4 × 4 邻域的绿色通道峰值超过 64 时回退到双线性。天空历史也做邻域裁剪。快速边缘、遮挡解开和独立运动的阴影仍可能拖影或撕裂。

### 重训与校准

默认使用本地训练的 [mob_2x.f32](../src/vision/paper_rendering/mob_2x.f32)。它包含 16,384 个小端 float32，大小 65,536 字节。相位按 y、x 排列，每点对应按行排列的 4 × 4 核。构建时 [embed.py](../src/vision/paper_rendering/embed.py) 检查大小、有限性、权重和，并将查找表与 Slang 编译的 SPIR-V 一同嵌入库。运行时没有 PyTorch 依赖。

在可导入 PyTorch 和 NumPy 的 Python 环境运行以下命令。该过程不访问网络，也不覆盖引擎的默认权重。

```powershell
python tools/paper_rendering/train_lut.py build/retrained/mob_2x.f32 --seed 3657424 --steps 5000 --threads 2
python tools/paper_rendering/calibrate.py build/retrained/calibration.json --steps 3000 --seed 7424
Get-FileHash build/retrained/mob_2x.f32
```

- MLP 为 2 → 16 → 32 → 64 → 16，使用 tanh、Adam、学习率 0.001、β 为 0.9 和 0.999、ε 为 0.0001。对程序生成的带限纹理用傅里叶平移得到参考。先拟合三次核 900 步，再用 1、2、4、6 次反复重采样的 1−SSIM 优化。对称性、直流归一化、整数相位精确取点、训练纹理与预热是复现选择。
- 本机 PyTorch 2.13.0 CPU，两次训练得到相同 SHA-256，`f6ad43d602b50f6c595024aececc445e92994ee16c7055fd0826bd3108947b07`。不同 BLAS、线程数或 PyTorch 版本可能造成数值差别。独立留出集反复重采样 8 次的 SSIM 为双线性 0.873280、三次 0.978406、学习核 0.987352。此处用训练时的 7 × 7 均值窗口，和整帧评测分开。
- TD 与 TB 的实验以运动对齐的合成图块为输入，训练用逐步变陡的 sigmoid，评估用硬阈值。1,024 个留出图块上拟合约为 0.000225 和 0.04788。SR 的 SSIM 由 0.9195 升至 0.9690，插值却由 0.9107 降至 0.8827，因此引擎沿用论文值。
- 另做了作者公开研究用表的独立对照。若已自行取得 [作者工程](https://github.com/Mob-FGSR/MobFGSR) 中版本 `df7ed207ed66d53dc44518ce12572cd49015c125` 的 `resources/lut.exr`，可用 `python tools/paper_rendering/import_lut.py PATH_TO_EXR build/research/lut.f32` 校验、转换和归一化。在单独构建目录配置 `-DCORONA_MOB_LUT=绝对路径`。作者材料按原项目 CC BY-NC 4.0 条款使用，本仓库不含这些权重。

## Hillaire 天空与大气

[atmosphere.slang](../src/vision/paper_rendering/atmosphere.slang) 计算球壳交点、气体密度、Rayleigh 和 Cornette–Shanks 相函数、Beer–Lambert 透射率以及逐段源项的解析积分。坐标系 Y 向上，光学计算的距离以千米计。默认世界坐标每单位一米。相机高度按相机 Y 减去环境地面高度计算，最低为 1 m。引擎光照使用近地环境全景，按相机高度变化的天空与空气透视由画面合成阶段处理。

| 表 2 对应阶段 | 桌面档 | 移动档 | 更新条件 |
| --- | --- | --- | --- |
| 透射率 | 256 × 64，40 步 | 同桌面档 | 行星或介质变化 |
| 多次散射 | 32 × 32，64 方向，20 步 | 同桌面档 | 行星或介质变化 |
| 可见天空 | 200 × 100，30 步 | 96 × 50，8 步 | 太阳方向、高度、散射开关、档位或介质变化 |
| 空气透视 | 32³，30 步 | 32 × 32 × 16，8 步 | 另受投影、相机朝向和覆盖距离影响 |

- 地球半径 6360 km，大气层顶 6460 km，地表反照率 0.3，米氏各向异性 g = 0.8。瑞利散射系数为 (0.005802, 0.013558, 0.033100) km⁻¹，米氏散射为 0.003996 km⁻¹。臭氧吸收为 (0.000650, 0.001881, 0.000085) km⁻¹，密度在 25 km 达峰值，向两边各 15 km 线性降为零。
- 第 4 节排印的密度指数与 [作者参考实现](https://github.com/sebh/UnrealEngineSkyAtmosphere) 有出入。本实现按参考实现让密度随高度衰减，瑞利标高 8 km、米氏标高 1.2 km。默认米氏总消光为 0.00444 km⁻¹，扣除散射后吸收为 0.000444 km⁻¹。另提供 `day_table1.png`，仅将吸收改成表 1 的 0.00440 km⁻¹，便于在相同曝光下比较。
- 多次散射按式 5–10，从 64 个 Fibonacci 球面方向并行积分二阶项与回传因子 f，组内归约后求 `Ψ = L₂ / (1 − f)`。为防止病态参数使几何级数发散，将 f 限制在 0.99999 以内。查找表按单位太阳照度存储。可见天空围绕真实地平线分区，避免跨地平线混合，太阳盘另行合成。
- 空气透视体积覆盖 32 km。近处在相机原点和第一层之间插值。体积用 RGB 保存入射光、A 保存三通道平均透射率。视距超过体积、相机在大气外或指定局部阴影时改为逐像素积分。地面大气使用球形地球，普通引擎场景的地表仍由原有几何与材质着色。
- `SunShadow` 接口接受正交太阳深度和三行相机相对千米坐标到归一化光空间的变换矩阵。演示对 13.8 km 处同一山脊生成 1024 × 512 正交深度图，按 96 步逐像素积分，仅遮挡直接入射项。普通 Vision 视口尚未自动提供级联阴影图。太空示例中的尘埃行星和小行星用于测试曲率与介质变化。

## 评测与复查

### 运行测试

```powershell
# 首次运行前先按上文构建 -Engine
ctest --test-dir build/paper-repro -C RelWithDebInfo -R 'paper_rendering_|VisionPaper' --output-on-failure -j 1

# 不链接引擎宿主的两个测试
ctest --test-dir build/paper-lab -R 'paper_rendering_' --output-on-failure -j 1
```

1. [独立 GPU 检查](../src/vision/paper_rendering/demo.cpp) 验证二次运动、遮挡竞争、插值分支、抖动、SR 历史、切镜、亮度、太阳盘滤波、透射率范围、解析垂直光学厚度、缓存失效、空气透视、真空、太空和局部遮挡。另有 [序列回放](../tools/paper_rendering/check_sequence.py) 正反例。
2. [引擎检查](../tests/integration/test_vision_engine_scene.cpp) 用真实资源导入、Vision G-buffer 和 Horizon 显示缓冲验证天空、单散射、I、E、SR、ISR、ESR、ReSTIR。检查平移向量的符号和量级、物体距离、天空、FOV 切换、裁剪面变化、翻转、奇数尺寸和每对帧只推进一次积分器。专用 [SDK 样例](../src/vision/paper_rendering/scene.cpp) 另外从公开引擎入口做完整截图。
3. `--demo` 生成 960 × 540 的运动单帧和 1280 × 720 的大气示例。运动对照涵盖加速小球、旋转叶片、栏杆与亮度变化。单帧的对照 t 为 0.5、1、1.5。可在离线页中切换参考、匀速、双线性、三次核和式 2 原式。
4. `--evaluate` 每个场景先输入 3 帧，再评估 8 个时刻。纯帧生成 720p，SR 系列从 540p 到 1080p。`--long` 改为每场景 150 个时刻，纯帧生成也在 1080p。小球改为有界往返运动，运动向量按实际前后位姿求差。参考图在目标时刻重新求值，每像素 3 × 3 子样本。参考图不进入重建历史。
5. RGB PSNR 取线性空间、峰值 1。SSIM 取线性 Rec.709 亮度，窗口 11 × 11、σ = 1.5、只统计完整窗口。每帧分别计分后做算术平均。长序列额外计算固定屏幕位置相邻帧误差之差的绝对值，按 RGB 全像素平均，首个时刻留空。该指标用于补充观察时间变化，未做运动补偿。
6. `sky/sky.csv` 与 192 步 GPU 积分比较，仅估计离散误差。[独立 CPU 参考](../tools/paper_rendering/sky_reference.cpp) 在近地 2 m、太阳高度 34° 和 1° 的设置下关闭太阳盘与地面反照，在每个视角取 12 × 8 个方向。双精度 384 步嵌套积分求单散射，另与 192 步对照。二阶及以上使用 delta tracking 和 ratio tracking 采样，最多 40 阶。默认每方向每通道 262,144 条路径。输出每个采样点的辐亮度、统计标准误差和汇总 RMSE。
7. `gpu_timings.csv` 为完整命令序列的 GPU 时间，`gpu_stages.csv` 为插入分段时间戳的单独测量。4 次预热后测 25 次，报告中位数与第 24 个有序样本，即最近秩 P95。只计 GPU，剔除 CPU 场景生成、回读、保存文件与交换链。I、E、ISR、ESR 从已有历史开始，`SR_plus_ISR` 与 `SR_plus_ESR` 包括当前 SR 和数据复制。

### 本机实测

Windows x64、GTX 1650 Ti、Vulkan、RelWithDebInfo、Slang 2026.11。三个自建场景各 150 个时刻。下表每行 450 帧，各 447 对时间差。长序列所有输出均为 1080p。

| 方法 | PSNR / dB ↑ | SSIM ↑ | 时间差绝对误差 ↓ |
| --- | ---: | ---: | ---: |
| 插值 I | 30.823 | 0.9218 | 0.02052 |
| 匀速插值 | 28.124 | 0.9066 | 0.02231 |
| 外推 E | 26.084 | 0.8862 | 0.03765 |
| 匀速外推 | 23.748 | 0.8646 | 0.04073 |
| 2× 超分 SR | 30.431 | 0.9118 | 0.02073 |
| 2× SR，历史重投影改用双线性 | 29.984 | 0.9089 | 0.02163 |
| 插值超分 ISR | 28.858 | 0.8860 | 0.02730 |
| 外推超分 ESR | 25.338 | 0.8468 | 0.04634 |

| 方向组 | 单次散射对全散射 CPU 参考的 RGB RMSE ↓ | 多次散射对同一参考的 RGB RMSE ↓ |
| --- | --- | --- |
| 白天 | 0.001930 / 0.005788 / 0.017465 | 0.000454 / 0.000923 / 0.002213 |
| 近地平线 | 0.001344 / 0.001676 / 0.002955 | 0.000581 / 0.000348 / 0.000319 |

单独测得的 GPU 中位耗时为 720p 天空和空气透视全量更新 0.683 ms，复用查找表 0.302 ms。720p 的 I 和 E 分别 2.363 ms 和 1.663 ms。从 540p 到 1080p 的 SR 加 ISR 为 4.516 ms，SR 加 ESR 为 3.498 ms。测试中全部路径使用同一块桌面显卡。视频导出的 15 fps 与 30 fps 是时间轴设置。

### 使用自己的帧序列

输入文件从 `00000` 开始连续编号，每帧一对。每个文件严格为 `width × height × 16` 字节，无文件头、无行填充、从上到下按行存储小端 float32 四元组。

| 文件 | 通道含义 |
| --- | --- |
| `00000.color.f32` | 非预乘线性 R、G、B、A，重建不读取 A |
| `00000.guide.f32` | x、y 是上一帧到当前帧的像素位移，z 是抖动编码，w 是从相机到交点的距离，天空填 0 |

抖动缺省为 0。有抖动时，给定输入像素单位下的 `jx, jy ∈ [−0.5, 0.5]`，令 `qx = round((jx+0.5)×2047)`，同理得到 qy。把整数 `1 + qx + 2048×qy` 数值转换为 float32 写入 z。C++ 可直接调用 `pack_jitter`。第一帧不使用运动历史。外部序列只加载渲染得到的真实帧，普通 MP4 缺少这里使用的 G-buffer 信息。

```powershell
# 输入目录、输出目录、宽、高、帧数、倍率、时间偏移
.\build\paper-lab\corona_paper_demo.exe --sequence .\frames .\build\replay 960 540 30 2 0.5
```

倍率可为 1 或 2。α 需要严格在 0 和 1 之间。第 n 帧的结果在 `0000n_real` 或 `0000n_SR`。从第二个输入开始，I / ISR 对应时刻 n−1+α，E / ESR 对应 n+α。线性值保存在 `.rgba32f`，同时输出 sRGB PNG 预览。用于游戏或交互模拟时，直接调用 [GPU 接口](../src/vision/paper_rendering/rendering.h)，避免经文件回放。

## 范围与来源

- Yang 等，*Mob-FGSR: Frame Generation and Super Resolution for Mobile Real-Time Rendering*，SIGGRAPH Conference Papers 2024，[论文 DOI](https://doi.org/10.1145/3641519.3657424) 与 [作者项目和补充材料](https://github.com/Mob-FGSR/MobFGSR)。
- Sébastien Hillaire，*A Scalable and Production Ready Sky and Atmosphere Rendering Technique*，Computer Graphics Forum 2020，[论文 DOI](https://doi.org/10.1111/cgf.14050) 与 [作者项目](https://github.com/sebh/UnrealEngineSkyAtmosphere)。
- 复现对象为两篇论文的主要算法和可在当前工程独立验证的实验。未使用论文团队的原始 Unity / UE 评测序列、训练集、手机或相同 GPU，也未复测所有第三方竞争方法。对照中的匀速版本只去掉加速度项，双线性版本只替换历史滤波器。图像、测量值和硬件时间只适用于本项目所列条件。
