# P7 Windows 共享 SDK 验证

本轮在 Windows x64、MSVC 19.52、Ninja Multi-Config Release、CEF ON 下验证共享场景 SDK。实际比较对象是 P0 的 `rollback/SDK` 与 P7 的 `package-sdk` 归档解压目录。运行时使用 RTX 2080、581.80 驱动和 Vulkan 验证层。

| 版本 | CoronaEngine | Horizon |
|---|---|---|
| P0 | `cdcb84afff040a623df7515bf29eb5d57289e341` | `9ae453efe2b2e126f3d38756819adb7fa8ce4c6c` |
| P7 重新配置时 | `3c2ee09a15852da4e7f78c996fe31140b632375b` | `63af937ff815ddebc8933dfe803271f3a3bedbeb` |

最终包包含 `4b47877d` 对 Slang 依赖变更的处理以及 `3c2ee09a` 对首帧视图创建期间 ECS 请求等待的修复。重新配置后执行了离线编译和 SDK 重链接。其后的空构建未重复编译或链接，仍执行热更新库的 `copy_if_different` 检查。

## 结果

| 检查 | 结果 |
|---|---|
| 安装包、导出、C API 和结构布局 | 4/4 通过 |
| 多线程与 Wolf 模型 | 2/2 通过 |
| 旧版及新版 C11、C++20 客户端分别加载两版运行时 | 8/8 通过 |
| 相同的 `ce_*` 导出名与序号 | 121/121 |
| 两版消费端成功编译的布局与尺寸静态断言 | 各 155 项 |
| ZIP 与 CMake 安装目录逐文件比对 | 66 个文件均相同，归档 CRC 验证通过 |

公开头 SHA-256 均为 `96ebbe7b61c19d008a9bac4e33751891f693556c03bf321874ff6efdc2d11f58`。归档 `corona-sdk-0.5.0-win64.zip` 共 82,677,964 B，SHA-256 为 `5fb35efa2d6798e1de1a78d16f17bd87dc18c65eb1c472a872f42ae08ffcd38b`。解压后 P7 的 `corona_sdk.dll` 为 10,358,272 B，SHA-256 为 `d7d556c8d8fd5fa72432b99751685cd40956a96065104184f56fab926f305db7`。发布归档未包含开发机的着色器缓存，CMake 导出文件未发现构建工作树或用户目录路径。

构建时离线编译并嵌入 34 个 Mechanics 模块。四次加载 P7 的独立进程均记录 34 次 SPIR-V 命中、0 次未命中，包含首次运行的空目录。各宿主日志未发现 Vulkan 验证错误。本检查与其他功能测试同时进行，仅统计命中情况。独立性能采集另行报告。

## 分发修复

- 上游 `77a78a42` 移除了安装步骤必需的 [C ABI 参考](../c-abi-reference.md)。确认从 `67fc0ae3` 到当前版本的公开头一致后，恢复同版参考。P0 回滚包使用了相同文档。新的安装流程无需检出旧源码。
- Horizon 从宿主程序所在目录读取 Slang 内置文件。SDK 测试中会初始化场景系统的可执行文件与 GPU 运行时处在同一输出目录，避免仅向 PATH 添加 DLL 目录后仍丢失着色器文件。
- DLL 实现发生改变而导入库保持不变时，Ninja 原先会跳过测试客户端的重链接及复制步骤，测试目录中的 DLL 可能过期。现在两个共享 C API 客户端显式依赖 DLL 文件。复验前已核对客户端旁、链接输出和解压包内的 DLL 完全一致。
- [导出测试](../../tests/sdk/check_shared_exports.cmake)逐名核对公开头与 DLL 导出表。负对照把临时头的 `ce_abi_version` 改名，符号数仍为 121，测试报告了缺失和多出的名称。
- [安装消费测试](../../tests/sdk/package_smoke/run_package_smoke.cmake)检查插件和 Slang 文件，按 README 部署整个 `bin` 到纯 C 宿主旁，在独立工作目录中使用仅含 Windows 系统目录的 PATH。首次 Python 烟测发现虚拟环境会转发到原始安装目录中的解释器，那里没有 Slang 内置文件。现使用独立目录内的解释器副本，保留原标准库位置，加载 `_ctypes` 时临时加入 Conda 的 libffi 目录。Python 宿主和原生宿主都需要将 SDK 资源部署在实际可执行文件旁。
- 编辑器信号端到端测试使用当前服务接受的 v2 项目，保存后按 Actor 的 GUID 核对 JSON 场景坐标。编辑器信号清单覆盖 `ui.load`、`ui.render`、`ui.save`，与 `host/bootstrap.py` 统一。项目与 UI 服务的 40 个 Python 用例全部通过。
- [双向对照工具](../../tests/horizon_baseline/compare_sdk.py)分别使用两个包的头文件、导入库构建 C11 和 C++20 宿主，并复编结构尺寸和字段偏移断言。将各宿主与两个版本的完整运行时分别组合，进程工作目录互相独立。C++ 宿主也只调用公开的 C ABI。场景烟测覆盖几何、力学、创建场景与 Actor、推进一帧、销毁和关机。光学渲染由独立场景测试覆盖。

## 复现

在 x64 开发者 PowerShell 进入迁移仓库，将 `$p0` 设为只读基线目录，`$out` 设为新的输出目录。

```powershell
$tree = 'build/tests/release-shared'
New-Item -ItemType Directory -Path $out -Force | Out-Null
cmake --preset tests-release -B $tree -DCORONA_SDK_SHARED=ON -DCORONA_ENABLE_CEF=ON -DBUILD_TESTING=ON -DCORONA_MECHANICS_PRECOMPILE=ON
cmake --build $tree --config Release --parallel 2 --target corona_sdk corona_sdk_c_api_tests corona_sdk_c_api_layout_tests corona_sdk_c_api_threads_tests package-sdk
$env:VK_INSTANCE_LAYERS = 'VK_LAYER_KHRONOS_validation'
ctest --test-dir $tree -C Release --no-tests=error --output-on-failure -j 1 -R '^(SdkCApiTests|SdkCApiLayoutTests|SdkSharedExports|SdkInstalledPackageSmoke)$' --output-junit "$out/sdk.xml"
ctest --test-dir $tree -C Release --no-tests=error --output-on-failure -j 1 -R '^(SdkCApiThreadsTests|SdkCApiModelTests)$' --output-junit "$out/sdk-extra.xml"
$zip = Get-Item "$tree/dist/corona-sdk-*-win64.zip"
Expand-Archive -LiteralPath $zip.FullName -DestinationPath "$out/unpacked"
.venv/Scripts/python.exe -B tests/horizon_baseline/compare_sdk.py --baseline "$p0/rollback/SDK" --candidate "$out/unpacked/$($zip.BaseName)" --out "$out/compat"
```

本机输出位于 `.workspace/p7/sdk/`。最终包构建日志为 `build-3c2ee09a.log`，重链接和空构建见 `relink.log`、`noop-recheck.log`。验收结果见 `sdk-summary.json`、`sdk.xml`、`sdk-extra.xml`、`sdk-full.log`、`sdk-extra-full.log`、`compat/summary.json` 与 `checks.log`。首轮归档及解释器的部署失败记录保留在 `0171bf43/`，发现 DLL 过期时的测试记录保留在 `before-dll-refresh/`。
