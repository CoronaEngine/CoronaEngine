# SDF 查询与骨骼更新实验

这里保存的是四场景 GPU 对照使用的实验代码。基线为 CoronaEngine `aa32f9184` 和
Horizon `b85f5fab`。这些程序独立于默认构建，补丁只用于隔离的源码副本。
正式运行时不读取这些文件。

## 离线复核

在仓库根目录使用 Python 3.10 或以上版本，以下步骤只用标准库。

```powershell
$tool = (Resolve-Path tests/tools/sdf_wavefront).Path
python -m unittest discover -s $tool -v
git -C Horizon apply --check "$tool/horizon-wavefront.patch"
git -C Horizon apply --check "$tool/horizon-grid.patch"
git apply --check "$tool/corona-pose.patch"
```

给 `split_gi.py` 传入 Horizon 导出的完整软件追踪计算程序。选用带
`ReSTIR GI shared PT initial candidates` 标记、包含宏定义和源码注释的 Slang 文件。
两条命令分别生成压紧射线和保留像素位置的版本。输出目录必须是新目录。

```powershell
python "$tool/split_gi.py" $source .workspace/sdf-test/compact
python "$tool/split_gi.py" $source .workspace/sdf-test/slots --keep-slots
```

生成器保留 `expected.slang`，输出六个阶段和状态布局摘要。阶段依次为初始化、着色前段、
遮挡查询、着色后段、最近命中、收尾。每条路径最多挂起一条请求。前后两次查询复用同一块队列，
通过原像素编号回写。路径长期状态按像素存放，列内仅打包总是一起写回的值。

生成器依赖这个版本的声明、路径循环、相机命中复用、GISample 布局和退出点注释。
只适用于已核对的 32 线程波、32 × 1 × 1 工作组及单视图全帧派发。不能据此推断
任意程序都能安全拆分。原始源文件检查只能发现输入不一致，无法证明控制流等价。

## 隔离构建

在配套版本的独立检出中选择下面一种配置。每个配置使用独立的 DLL、Slang 目录和编译缓存。
补丁路径相对于各自仓库根目录。对隔离副本执行上面的命令时去掉 `--check` 才会应用变更。

| 目标 | 编译定义 | 所需补丁 |
|---|---|---|
| `scene.cpp` 连续对照 | 无 | 无 |
| `scene.cpp` 查询拆分 | `SDF_WAVEFRONT` | Horizon 的 `horizon-wavefront.patch` |
| `scene.cpp` 蒙皮提交计时 | `SDF_POSE_TIMING` | CoronaEngine 的 `corona-pose.patch` |
| `grid.cpp` 局部场对照 | 无 | 分别使用原始 Horizon 和 `horizon-grid.patch` |

- 使用 Windows、MSVC、C++20、Vulkan 和 RelWithDebInfo。场景程序沿用
  `corona_vision_skinned_geometry_tests` 的包含目录和链接依赖。局部场程序使用
  Horizon 测试的 DSL 和生成器依赖，并加入 `Horizon/src/dsl/arguments` 包含目录。
  两个文件各自有一个 `main`，单独编译。复用工程的构建参数，不要共用不同版本的导出表。
- 查询补丁同步改变实验版 CPU 和 Slang 的私有场景表，增加诊断缓冲绑定。用修改后的 Horizon
  重建 `corona-gpu-runtime`，将配套导入库链接到场景程序。每个进程只允许一个目标管线。
  实验通过进程级状态和测试专用导出控制，不能部署给编辑器或多视图应用。
- 姿态补丁在蒙皮和桥接单元中增加时间戳。计时全局变量由同一个场景测试可执行文件提供。
  将修改后的两个编译单元直接链接到该测试，保持原有的最终同步。它与查询补丁分开测量。
- 网格补丁测试每工作组 256 槽候选合并及 96 格宽面分工。使用原始面 ID，
  比较 `CONTENT139` 及全量和增量的有效数据。这里的参数仅用于复现该实验。

## 输入与检查

`scene input.pt output.bin 40` 使用本机导出的二进制测试夹具，文件按小端顺序存放。
输入包含宽高、场景分块数、角色顶点数、面数、关节数、姿态数七个 uint32，随后是相机、
场景分块、蒙皮网格以及每姿态五个角色的矩阵。相邻的 `input.pt.materials` 提供真实材质与贴图路径。
数据结构与基线的 C++ 布局一致。场景、贴图、姿态、生成代码、设备缓存及回读文件均不随源码分发。
只读取可信的配套夹具，使用独立的空工作目录和新输出文件。

- 设 `OC_SOFTWARE_TRACE=1`、`VISION_STAGE_PROFILE=1`。两次运行保持相同的 `SHIFT` 和
  `WAIT_MS`。前八帧预热，随后静止八帧、平移八帧、相机与角色同时运动十六帧。
- 查询配置额外设置 `STAGES139` 为生成目录的绝对路径、`COUNT139=6`、`DEPTH139=16`、
  `VERIFY139=0`。用 `FLIP139=0` 连续启用，用 `FLIP139=1` 做同进程交替。
  只用独立连续序列比较图像。计时版每像素预留 2048 B，另有 4096 B 头部。
  16 轮只覆盖已验证的有限深度。要求日志含 `PLAN139 6`、`CHECK139 0 0 0` 和
  `BENCH done`。缺少任一项就丢弃试次。输出包含插帧、超分和独立的 `.vis` 可见性文件。
- 姿态配置用 `REPEATS139` 指定交替轮数。按相同姿态配对读取 `PHASE139`。
  主机等待和 GPU 时间有重叠，不能直接相加。
- `grid input.pose actor_count repeats pause_ms order.map` 读取顶点数、面数、动作数三个
  uint32，随后是三元索引数组和每个动作、每个角色的边界、变面位图与新旧位置。
  `order.map` 为每面一个 uint32 的顺序表，原始顺序为 0 到面数减一。
- 温控由外部监测进程负责。原实验在 56°C 暂停，57°C 停载，读数异常即中止。
  `THERM_PAUSE` 指定的文件存在时场景程序会在帧边界等待。该机制无法独立提供温度保护，
  网格测试也需要外部停载保护。离线复核无需运行 GPU。
