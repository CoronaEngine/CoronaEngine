# Vulkan 命令缓冲区计时

适用于 Windows x64、Vulkan SDK 1.4、CMake 4、MSVC 和 Python 3.11 以上。显式层只在目标子进程内启用，使用相对路径清单，无需系统注册。探针会增加开销，应在独立的正确性测试通过后另行运行。

## 构建和采样

在仓库根目录的 x64 Developer PowerShell 中执行。示例用环境变量 `P0_ROOT` 和 `P1_ROOT` 指向两组 Release 构建目录，可替换为任意路径。P0 下应有 `offscreen` 和 `mechanics`，P1 下应有 `offscreen`。离屏程序从各自 `results` 复制两个输入，并核对六份未插桩原始回读。Mechanics 需要对应的 `result.json`。

```powershell
$tool = "$PWD/.workspace/timing-build"
$base = $env:P0_ROOT
$next = $env:P1_ROOT
cmake -S tests/horizon_baseline/timing -B $tool -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build $tool --parallel 2
python -B "$tool/repeat.py" --base $base --candidate $next --out "$PWD/.workspace/timing-runs"
```

每次指定新的绝对输出目录。程序串行执行三轮，每轮轮换项目顺序。根目录的 `rounds.csv` 和 `summary.json` 汇总结果。各轮子目录保留日志、应用输出、原始计时 CSV 和单次汇总。脚本读取各构建目录的 `CMakeCache.txt` 确认 Release 配置，若 SDK 含有 `stamp.json` 则同时记录提交号。

也可单独采样。从源码目录调用脚本时用 `--layer-dir` 指定构建后的 DLL 和清单目录。调用构建目录中的脚本时默认使用其相邻的 `layer` 子目录。

```powershell
python -B "$tool/gpu_time.py" --kind offscreen --cwd "$next/offscreen" --out "$PWD/.workspace/gpu-frame"
python -B tests/horizon_baseline/timing/gpu_time.py --layer-dir "$tool/layer" --kind mechanics --cwd "$base/mechanics" --out "$PWD/.workspace/gpu-mechanics"
python -B "$tool/gpu_time.py" --cwd "$base/mechanics" --out "$PWD/.workspace/gpu-custom" -- "$base/mechanics/mechanics_baseline.exe" "{out}/result.json"
```

自定义命令接受 `--` 后的程序和参数，用输出目录替换 `{out}`。该模式只核对退出状态、提交和时间戳。若要额外检查 Vulkan 有效性，单次采样可加 `--validate` 加载 SDK 的 Khronos 层，验证耗时应单独保存。

若测试使用的共享 DLL 在进程退出时未销毁 Vulkan 设备，可在测试入口包含 `flush.h`。所有提交和读回结束、各线程停止访问队列后，在设备仍可用且尚未执行关闭逻辑时调用一次 `flush_gpu_timestamps();`。未加载计时层时该函数不做任何操作。已显式导出的设备在销毁时不会覆盖测试结果。

## 指标与限制

- 每次录制使用一对时间戳，分别位于 TOP_OF_PIPE 和 BOTTOM_OF_PIPE。显式导出或设备销毁时一次排空并读取。按队列族计算 `((end - start) mod 2^timestampValidBits) * timestampPeriod`，假设区间短于一次回绕。
- `device-*-submissions.csv` 保存 tick、GPU 区间、主机 `vkQueueSubmit2` 调用耗时、直接 dispatch 和 draw 次数。`device-*-waits.csv` 保存主机 `vkWaitSemaphores` 调用耗时和返回码。原始时长单位为纳秒，汇总单位为微秒。GPU 区间含拷贝和同步影响，不同队列可能重叠，区间总和不能视为整帧耗时。
- 每轮离屏共 12 次提交，仅统计第 3 至 7 次的五帧，排除上传、预热和读回。每帧应有 1 次 draw、5 次 dispatch。汇总同时给出每轮中位数和 15 帧合并中位数。
- Mechanics 按测试执行顺序和提交数切分七组，核对每组直接 dispatch 数和未插桩输出。逐组统计所有提交的 GPU 区间之和。
- 仅支持 Horizon 每次 `vkQueueSubmit2` 提交一个一次性主命令缓冲区的路径。每设备最多 8192 次录制。传输专用队列需要设备已启用 `hostQueryReset`。检测到时间戳缺失或输出变化会返回非零退出码。其他提交 API 不在采集范围内。

## 首帧管线创建诊断

单独配置 `-DCE_PROFILE_PIPELINE_CREATION=ON`，显式层会记录 `vkCreateComputePipelines` 调用的主机耗时。按 SPIR-V 字节数和 FNV-1a 指纹关联同一次运行的着色器缓存与内核生成日志。多管线调用只记录整次时长，未知模块保留空名称。多个线程可能同时编译，不能把所有调用相加当作首帧时间。常规 P0 时间戳对比保持该选项关闭。

```powershell
$tool = "$PWD/.workspace/startup-build"
$bin = "$PWD/build/core/release/bin/Release"
$out = "$PWD/.workspace/pt-startup"
$cache = "$PWD/.workspace/vision-perf/pt/cache"
cmake -S tests/horizon_baseline/timing -B $tool -G Ninja -DCMAKE_BUILD_TYPE=Release -DCE_PROFILE_PIPELINE_CREATION=ON
cmake --build $tool
python -B "$tool/gpu_time.py" --cwd $bin --out $out -- "$bin/corona_vision_baseline.exe" "{out}/images" pt 2 4 $cache
python -B tests/horizon_baseline/timing/pipeline_cost.py $out $cache
```
