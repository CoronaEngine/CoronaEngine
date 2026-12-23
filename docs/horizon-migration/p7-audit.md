# P7 · 注册清单、CI 与旧接口审计

本次清单以 Windows x64 Release 的 CEF ON 为准。P0 为 CoronaEngine `cdcb84af`、Horizon `9ae453ef`。候选清单取自 P6 提交 `4e20e44b` 之后的 P7 工作树、Horizon `63af937f`。下列数字描述 CTest 注册情况，实际执行结果由 JUnit 另行验收。

| 构建 | 已注册 | 对照 |
|---|---:|---|
| P0 动态 SDK | 109 | 从原工作树复制 CTest 元数据到临时目录后枚举 |
| P7 动态 SDK | 121 | 原 109 项全保留，新增 12 项 |
| P7 静态 SDK | 143 | 启用 P0 参考数据，含 10 项重点测试 |
| P7 两树并集 | 145 | 119 项共有，24 项仅静态树，2 项仅动态树 |

动态构建新增 `ComputeStageTests`、`FollowCameraTests`、`KernelRecordingTests`、`ShaderLayoutTests`、`ShaderLibraryIncrementalTests`、`SpirvIncrementalTests`、`UiIndexedDrawTests`、`VisionQueueInteropTests`、`VisionReSTIRHistoryTests`、`VisionReSTIRMathTests`、`VisionReSTIRSharedReblurTests`、`VisionShaderHotfixTests`。没有删除或更名。保留原名的 `VisionSharedDisplayTests` 改用独立的 PT 测试可执行文件。

仅动态树注册 `SdkInstalledPackageSmoke` 和 `SdkSharedExports`。静态树多出 21 项 SDK、桥接及示例消费者测试，另有三项依赖 P0 图像目录的 Optics、UI 与弹窗测试。原始 P0 的 `stock.xml` 只包含 13 个测试，12 项通过，`UiMultiSurfaceSmoke` 返回 77，后续 `multisurface.xml` 单独复跑通过。以完整注册清单比较测试名可避免漏掉那些没有进入 P0 抽测的用例。

## 验收和复现

[检查程序](../../tests/horizon_baseline/audit_ctest.py) 读取 CTest JSON v1、重点与全量 JUnit、动态 SDK 四项 JUnit。逐名核对，跳过、禁用、缺失、重复、失败和无法解析的结果会返回非零状态。可将一次全量运行拆成互不重叠的多个 JUnit 文件并传给 `--all`，出现重名时不会以最后一次执行覆盖前一次。只检查注册时用 `--inventory-only` 代替三个 JUnit 参数，输出明确标注该模式。

以下命令在迁移工作树根目录的 PowerShell 中运行。已有的 P0 测试树只读，示例中的 `$env:CORONA_BASE_ROOT` 指向其仓库根。候选静态配置为 `core-release`、`BUILD_TESTING=ON`、`CORONA_RENDER_REFERENCE=<P0 目录>`、`CORONA_SHADER_REFERENCE=<P0 目录>/offscreen/run1`。动态配置为 `tests-release`、`CORONA_SDK_SHARED=ON`。如已重配，须从实际测试目录重新生成清单。

```powershell
$p7 = "$PWD/.workspace/p7"
$src = (Resolve-Path "$env:CORONA_BASE_ROOT/build/tests/release").Path
$copy = "$p7/audit/p0"
Get-ChildItem $src -Recurse -File -Filter CTestTestfile.cmake | ForEach-Object {
    $dst = Join-Path $copy $_.FullName.Substring($src.Length + 1)
    New-Item -ItemType Directory -Path (Split-Path $dst) -Force | Out-Null
    Copy-Item -LiteralPath $_.FullName -Destination $dst
}
ctest --test-dir $copy -C Release --show-only=json-v1 | Set-Content "$p7/audit/p0.json" -Encoding utf8
ctest --test-dir build/core/release -C Release --show-only=json-v1 | Set-Content "$p7/inventory.json" -Encoding utf8
ctest --test-dir build/tests/release-shared -C Release --show-only=json-v1 | Set-Content "$p7/audit/release-shared.json" -Encoding utf8
$inventory = @('--baseline', "$p7/audit/p0.json", '--inventory', "$p7/inventory.json", '--shared-inventory', "$p7/audit/release-shared.json")
python -B tests/horizon_baseline/audit_ctest.py @inventory --inventory-only --output "$p7/audit/registration.json"
python -B tests/horizon_baseline/audit_ctest.py @inventory --focus "$p7/focus-final.xml" --all "$p7/all.xml" --rerun-all-issues "$p7/retry-python.xml" "$p7/retry-portable.xml" "$p7/retry-other.xml" --shared "$p7/sdk/sdk.xml" --output "$p7/ctest-audit.json"
python -B tests/horizon_baseline/audit_ctest.py @inventory --focus "$p7/focus-final.xml" --all "$p7/final-all.xml" --shared "$p7/sdk/sdk.xml" --rerun-all-issues "$p7/final-hotfix.xml" --output "$p7/ctest-final.json"
python -B -m unittest discover -s tests/horizon_baseline
```

首轮全量 137 项通过、5 项失败、1 项跳过。两个 Python 测试修正解释器环境，热更新夹具改用实际安装的 SDK，编辑器信号测试改用当前项目格式，桥接宿主补齐 Slang 部署。UI 多表面测试首次未设 `CORONA_RUN_GPU_SMOKE=1`，补设后在桌面执行。三份重跑报告覆盖全部六项，均通过。`--rerun-all-issues` 保留首次报告并要求重跑集合恰好覆盖所有失败和跳过，缺少、重复或混入其他测试均失败。第二条验收命令独立检查最终全量报告。

生产修复后的第二轮全量 142 项直接通过、0 项跳过。`VisionShaderHotfixTests` 在触发 CMake 重新配置时，由于热更新子进程未保留空值 `GIT_CONFIG_VALUE_0`，Git 无法解析继承的环境配置。单独在当前测试进程设置 `GIT_CONFIG_COUNT=0` 后，重配、编译、更换嵌套 shader、重载通过，随后在原始环境中再次通过（`check-hotfix.xml`）。没有修改用户 Git 配置。该宿主环境仍有重新配置时丢失空值的风险。两份验收均保留原始失败和复跑记录，最终共 143 项通过。10 项重点、4 项动态 SDK 必测均无跳过。扫描两次全量、重点及复跑的输出，未见 Vulkan 验证错误、设备丢失或同步危险。

另以真实 JUnit 核对了解析器，原始 P0 的返回码 77 会记录为跳过，P6 初次 SDK 测试的三个进程错误均记为失败，后续 P6 五项复测全部识别为通过。

## 旧接口检查

从仓库根运行下列 PowerShell 命令。对 P0 清单可将提交号 `cdcb84af` 放在 `--` 前重复查询。

```powershell
git grep -nIE '([Hh]elicon|EmbeddedShader|ShaderCompileScripts|HORIZON_BUILD_TOOLS|ExternalShader|\badd_header\b)' -- src include tests build_tools .github CMakeLists.txt
git grep -nIE '#[[:space:]]*include[[:space:]]*([<"](Codegen|Compiler)/|(GLSL|HLSL|SLANG)[[:space:]]*\()|RASTER_PAIRS|generated_shaders' -- src include tests build_tools .github CMakeLists.txt
git grep -nIE '(\bcall[[:space:]]*<|->call[[:space:]]*\(|Function::call\b|GroupMemoryBarrierWithGroupSync|\.slangh\b)' -- src include tests build_tools .github CMakeLists.txt
rg -l '\bcall\s*\(\s*"' src include tests build_tools .github
```

- 第一组从 P0 的 75 行变为 4 行。`build_tools/tests/test_horizon_package.py` 两处刻意构造旧安装和验证已删除的参数。另两处是 `tests/horizon_baseline/README.md` 和 `tests/optics_baseline/README.md` 对 P0 采集范围的描述。
- 第二组旧编译头、着色器生成宏与旧输出目录从 49 行变为 0 行。
- 第三组从 19 行变为 1 行。唯一匹配为 `src/concurrency/thread_pool.h` 的无参数任务调用。普通字符串调用仅在 `tests/sdk_bridge/test_bridge_dispatch.cpp` 发现，由 JSON 桥接测试使用。未发现仍需旧 Horizon 编译器的生产调用。

## 平台边界

[SDK 工作流](../../.github/workflows/sdk-ci.yml) 保留 Windows、Linux 与 macOS 的静态 SDK、窗口程序构建和无光学启动检查。Linux 安装 X11、Vulkan 和 SPIR-V 工具，显式构建 `corona_spirv_stages`。两项增量构建测试改为分别执行，各自启用 `--no-tests=error`，可单独发现任一测试漏注册。Linux 另跑验收工具自测。已在 Windows 本地解析 YAML 和检查 Bash 语法，两项测试均存在于本机清单。

当前 Windows 主机未提供可运行的 WSL Linux 或 macOS。以上属于工作流和构建脚本审计，没有实际运行这两个平台的 CI。GitHub 托管矩阵使用 `CORONA_SMOKE_OPTICS=0`，GPU 运行、真实场景和驱动行为仍需在对应图形环境单独验证。
