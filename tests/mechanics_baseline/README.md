# Mechanics GPU 对照测试

独立的可执行程序直接编译引擎中 6 个 Mechanics GPU 实现文件，使用安装包提供的 Horizon 运行库。无需启动编辑器或完整场景。机器需要可用的 Vulkan 设备、引擎所需的编译工具链、CMake 4、Ninja、已初始化的 EnTT 和 nlohmann_json。比较脚本仅使用 Python 3 标准库。

## 复现

在 x64 开发者 PowerShell 中进入含有本测试的仓库。示例中旧版源码和新版测试分属两个工作树。将环境变量 CORONA_BASE_ROOT 设为旧版工作树根目录，用独立目录保存每组构建和报告。

```powershell
$src = $env:CORONA_BASE_ROOT
$out = "$PWD/.workspace/p6/old"
$sdk = "$src/.workspace/horizon-package/release/prefix"
cmake -S tests/mechanics_baseline -B $out -G Ninja -DCMAKE_BUILD_TYPE=Release "-DENGINE_SOURCE_DIR=$src" "-DHorizon_DIR=$sdk/lib/cmake/Horizon"
cmake --build $out --parallel 2
ctest --test-dir $out --output-on-failure
```

若第三方依赖位于另一工作树，追加 `-DENGINE_DEPS_DIR=$src/third_party`。默认读取 SDK 前缀上一级的 `stamp.json` 中的 `source.head`。手动安装且缺少该文件时，传入 `-DHORIZON_REVISION=<完整提交号>`。报告中的引擎提交号取自配置时的 HEAD，不包含未提交的变更。切换版本时请重新配置。

换用待测的源码、SDK 和新构建目录，按相同步骤运行。用相同测试源码、相同配置和同一设备采集两组报告。若迁移改变了生产文件列表或 SDK 导出目标，需同步调整独立 CMake 工程的绑定。

```powershell
$candidate = "$PWD/.workspace/p6/mechanics"
python tests/mechanics_baseline/compare.py "$out/result.json" "$candidate/result.json"
```

## 解读

- MechanicsBaseline 按原顺序运行 7 组 GPU 用例。每组结束时重写构建目录下的 `result.json`，仅在全部用例返回后才标记 `complete`。运行结果需满足进程成功、`complete` 和 `passed` 均为真。
- 蒙皮和刚体速度覆盖 0、1、7、8、9、63、64、65、513 个元素。检查蒙皮权重、法线、UV、包围盒、缓存，刚体锁轴、阻尼、限速、睡眠、重置、四元数和负时间步。宽相按每页 64 对覆盖 63、64、65 对、场景去重和无效索引。
- 其余用例检查 65 个独立接触岛、反弹与拒绝、睡眠转换、常驻身份重排、批量提交、求解器到姿态和地面的速度传递，以及无顶点读回的蒙皮到碰撞更新、地面快照、三角形间隙、缓存和表面速度。
- 比较器输出 JSON 差值（待测值减参考值）。报告不完整、用例失败、阶段集合改变、离散输出不一致、浮点误差超过 `2e-5 * (1 + abs(reference))`，或任一用例的提交、等待、dispatch、上传、读回、设备拷贝计数增加都会返回非零退出码。字节计数来自引擎 `GpuPerformance` 记录点。
- `host_total_ms` 包含初始化、管线编译、校验和等待。阶段耗时可能嵌套。耗时差和 `same_config` 仅供排查，不设时间阈值。主机报告不含 GPU 时间戳。

## P6 扩展与性能对照

独立 CTest 工程还提供两组测试，不影响原有七项数据。旧版和新版必须用相同的测试源码分别构建。建议把原始 P0 路径设为只读参考，所有重建和样本放在新目录。

- `MechanicsExtended` 对应 `--extended`，生成 `extended.json`。检查独立调色板、缓存、跨帧休眠和唤醒、身份替换、销毁待提交所有者、跨页、堆叠顺序、归约到 4,097 岛、旋转、快速扫掠与滑动。两版报告同样交给 `compare.py`，保持原浮点容差和计数门槛。
- `MechanicsSteady` 对应 `--steady`，生成 `steady.json`。以固定 1/60 秒时间步预热 120 步，再采集 600 步。每步更新 513 个蒙皮顶点，批量推进 130 个常驻刚体并检查休眠，按每页 64 对枚举 65 个接触对，求解 65 个独立弹性接触岛，查询移动地面。各阶段是固定工作负载，接触求解初速度每步相同。计时区间包含提交、同步及必要回读，输出校验和写盘在区间之外。预热结束时清空引擎计数。

先用前述命令构建旧版，再在迁移分支的开发者 PowerShell 中执行以下命令。按本机实际路径设置 `$env:P0_ROOT`，确保其中保存了最初的 `mechanics/result.json`。验证时可启用 Vulkan 验证层，正式计时使用空闲机器。计时层构建方式见[时间戳工具](../horizon_baseline/timing/README.md)，关闭管线创建诊断。

```powershell
$root = "$PWD/.workspace/p6"
$candidate = "$root/mechanics"
$sdk = "$PWD/.workspace/horizon-package/release/prefix"
cmake -S tests/mechanics_baseline -B $candidate -G Ninja -DCMAKE_BUILD_TYPE=Release "-DHorizon_DIR=$sdk/lib/cmake/Horizon"
cmake --build $candidate --parallel 3
ctest --test-dir $candidate --output-on-failure
python -B tests/mechanics_baseline/compare.py "$env:P0_ROOT/mechanics/result.json" "$candidate/result.json"
python -B tests/mechanics_baseline/compare.py "$root/old/extended.json" "$candidate/extended.json"
python -B tests/mechanics_baseline/benchmark.py --baseline "$env:P0_ROOT/mechanics/result.json" --before "$root/old" --after $candidate --out "$root/perf" --layer-dir "$PWD/.workspace/timing-build/layer" --rounds 3
```

`benchmark.py` 每轮交换新旧版本运行顺序。每版用四个独立进程分别运行原七组和连续步进的主机、GPU 采集。各版本复用各自的着色器缓存，保留驱动缓存。追加 `--summarize` 可只校验和汇总已有原始记录。比较工具核对 P0 版本、配置、设备、驱动、原始输出、插桩前后结果、提交编号、每步派发序列及引擎计数。连续步进的 GPU 耗时按单步内各命令缓冲区时间戳区间相加，不含提交之间的空闲时间。各指标保留每轮结果及其中位数。

Windows 下可在完成上述采集后执行以下命令。程序在每轮创建空的临时运行目录，仅复制可执行文件、DLL 和 Slang 内置文件，然后运行原七项。它保留系统和驱动缓存，核对 P0 输出及两端构建版本，在已有测量目录的 `cold/summary.json` 中保存各轮主机耗时与管线编译开销。

```powershell
python -B tests/mechanics_baseline/cold_start.py --baseline "$env:P0_ROOT/mechanics/result.json" --before "$root/old" --after $candidate --out "$root/perf"
```

## P7 首次启动与失效验证

默认原生构建通过专用工具和同一组物理内核对象离线生成 34 个 SPIR-V 模块。运行时只提交设备和源码匹配的变体。P0 的源码中没有这项构建步骤。交叉编译或指定 `-DCORONA_MECHANICS_PRECOMPILE=OFF` 时沿用按需编译。首次启动的测量从空目录开始，复制最终可执行文件与运行依赖，包含内嵌模块的展开开销。构建时间单独记录。

```powershell
python -B tests/mechanics_baseline/verify_cache.py --baseline "$env:P0_ROOT/mechanics/result.json" --build $candidate --out "$root/invalidate" --require-embedded
```

验证程序只修改临时副本中的 Slang 内置文件。对不匹配离线浮点配置的设备可省略 `--require-embedded` 来检查按需编译及失效。逐轮检查首次启动、同大小的缓存文件修复（开启严格检查时）、改变内置文件和再次加载，并对照原始 P0 输出和计数。
