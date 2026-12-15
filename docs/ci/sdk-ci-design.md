# SDK build CI

## 目标

每次改动都能确认两件事：

1. **SDK 库本身在三个桌面平台都能编译**（`core` 目标家族）；
2. **SDK 能被外部消费**（`examples` 家族的 `corona_engine`，以及 `tests/examples` 里 `tests` 家族的 `shared_sdk_smoke` 能链接），并且 `shared_sdk_smoke` 能实际运行通过。

不覆盖的部分：窗口/渲染管线（需要 GPU 和桌面会话），由开发者在本地或示例机上验证。

## 工作流

`.github/workflows/sdk-ci.yml`，单工作流 + 三平台矩阵：

| matrix 项 | runner | 工具链 |
| --- | --- | --- |
| `linux-gcc` | `ubuntu-24.04` | GCC 13 |
| `macos-arm64` | `macos-14` | AppleClang / arm64 |
| `windows-msvc` | `windows-2022` | MSVC |

每个 job 的步骤：

1. checkout（`fetch-depth: 1`、`submodules: recursive`；`Horizon`/`CoronaEditor` 按主仓库 gitlink 浅克隆，`.gitmodules` 启用 `shallow = true`）；
2. 安装 CMake 4.x（presets 要求 ≥4.0，runner 自带 3.31）；
3. 安装 Python 3.12（`.venv` 引导要求 ≥3.10 的 CPython，拒绝 free-threaded 构建）；
4. 恢复 `.workspace/cache/dependencies` 缓存（key 含 OS 与 `binary_dependencies.py`/`.gitmodules` 的哈希）；
5. `cmake --preset core-release`：创建 `.venv`、安装 requirements、同步 submodule、获取固定版本二进制 SDK 并配置 core 目录；
6. `cmake --build --preset core-release --target corona_sdk corona_sdk_full`：编译 SDK 库本体；
7. `.venv 的 python build_tools/dev.py build corona_engine --configuration Release --target-family examples`：编译窗口宿主；
8. `.venv 的 python build_tools/dev.py build shared_sdk_smoke --configuration Release --target-family tests`：编译无头消费方（两种消费方现在分属 examples / tests 家族）；
9. 运行 `shared_sdk_smoke`（CI 无 GPU，运行时带 `CORONA_SMOKE_OPTICS=0` 退回最小场景栈），校验输出包含 `all checks passed`；
10. 失败时上传 `build/**/logs/**` 与 smoke 输出。

## 触发条件

- `pull_request`：仅当改动命中 `src/`、`include/`、`tests/`、`CMakeLists.txt`、`CMakePresets.json`、`.gitmodules`、`build_tools/` 或本工作流时运行；
- `push`：`main` 与 `fix/**`；
- `workflow_dispatch`：手动触发；
- 同一分支的新运行会取消旧运行（`concurrency.cancel-in-progress`）。

## 已知限制

- **首次运行慢**：每平台要拉取约 1 GB 的 CEF 归档和固定版本二进制 SDK，冷启动 40–60 分钟；缓存命中后主要耗时在编译。
- **未启用编译缓存**：项目没有接 `CMAKE_CXX_COMPILER_LAUNCHER` 的通用 ccache 钩子，因此只缓存二进制依赖。若后续编译时间成为瓶颈，再在 CMake 侧加 ccache 支持而不是在 CI 里硬塞。
- **没有产物发布**：CI 只验证构建，不产出可分发的 SDK 包。

## 验证方式

工作流落地前，同一组命令已在三台机器上手工验证过：Windows 本地（MSVC）、Ubuntu 22.04（GCC 13）、macOS arm64（AppleClang），其中 Ubuntu 与 macOS 还跑通了 `shared_sdk_smoke`。

## 落地过程中发现并修复的问题

工作流第一次真实运行暴露了三类问题，都已在本分支修复：

1. **Linux runner 系统开发包**：旧 Conan 配方需要的 X11/XCB 等开发包现已不再依赖；相关子系统默认关闭。
2. **macOS runner 标签不可用**：显式 `macos-14` 会被取消并报 `The configuration 'macos-14-arm64-us-default' is not supported`，改用 `macos-latest`。
3. **examples 家族在 Windows 上无法配置**：`shared_sdk_smoke`（现在属于 tests 家族的 `tests/examples`）的 `$<TARGET_PDB_FILE:corona_sdk>` 在静态 SDK 构建下没有 PDB，CMake 生成阶段报表达式求值失败；改为只在 `CORONA_SDK_SHARED` 打开时复制 PDB。

## 验证结果

分支 `fix/cef-platform-guards` 上的工作流运行（GitHub Actions run #9）：

| job | 配置 | 构建 | smoke |
| --- | --- | --- | --- |
| linux-gcc | 通过 | 通过 | `all checks passed` |
| macos-arm64 | 通过 | 通过 | `all checks passed` |
| windows-msvc | 通过 | 通过 | `all checks passed` |

冷启动整轮约 55 分钟（含三平台 CEF 归档与固定版本二进制 SDK 下载）。

## 后续可做

- `core` 家族的完整 `all` 构建在 Linux/mac 上仍会失败：`tests/` 里若干用例直接用了 Windows API（`GetDesktopWindow`、`_putenv_s`、`<process.h>`），与 CEF 家族开关无关，属于独立的可移植性任务。当前 CI 只构建显式 SDK 目标，不受影响。
- 若编译时间成为瓶颈，可在 CMake 侧接入 `CMAKE_<LANG>_COMPILER_LAUNCHER` 后加 ccache，而不是在 CI 里绕过项目配置。
