# 开发工具

本目录统一存放引擎和 Vision 的开发工具；Vision 源码位于 `src/vision/`。
构建使用根目录的 `build_tools/dev.py`；
复现 CLion 构建使用 `.agents/skills/clion-build-corona-engine/scripts/build.ps1`。

## Vision 工具

| 脚本 | 用途 |
| --- | --- |
| `check_svgf_images.py` | 比较匹配的 PT/SVGF 图片，检查误差、亮度和阴影 |
| `check_svgf_coffee.py` | Coffee 默认相机 800×1000 图片的背景亮带检查；依赖 `check_svgf_images.py` |
| `check_svgf_dark_edges.py` | 指定 ROI 内的暗边和覆盖伪影检查 |
| `check_svgf_temporal.py` | 至少 30 个连续帧的边缘闪烁检查 |
| `dev_verify/run_tests.py` | 运行已编译的 Vision `test-*.exe`，支持筛选和超时 |

图像工具需要 NumPy 和 Pillow，只分析输入图片，不负责渲染；每个脚本均支持 `--help`。
参考图与候选图必须使用匹配的相机、分辨率和显示变换。

测试运行器从仓库根定位构建目录；默认是 `cmake-build-release`，使用 CLion 配置时显式指定：

```powershell
python tools/dev_verify/run_tests.py --build-dir cmake-build-relwithdebinfo --tests test-param_schema
```

先通过当前工程构建流程编译所选测试。这里不使用运行器旧的 `--ensure-targets` 构建方式；
它自行选择 MSVC/Ninja，不保证与 CLion 工具链一致。运行器仅查找构建目录 `bin/` 下的
`test-*.exe`，不代替根工程的 CTest/Python 测试。其报告仍写入脚本同目录的
`report_unit_tests.md`；不要提交生成的报告。

## 已清理的旧流程

- 独立 Vision 构建、单文件编译及临时全量构建入口：绑定旧个人路径或工具链，当前构建入口没有调用。
- 配套后台状态、watchdog 和 timeout 脚本：只服务上述旧构建流程，没有找到保留代码中的调用。
- 旧一键验证与测试批处理入口：假定 Vision 自带构建目录，或依赖已移除的 `src/ocarina`。
- 旧格式检查入口：把仓库相对路径再次拼到 `vision/` 下，会漏检修改文件。
- 旧行数统计：依赖当前工作目录并统计已移除的 Ocarina/Python 布局。

清理前核对了仓库受版本控制的代码和文档、本地技能与 IDE 配置、实验脚本，
以及 Horizon、CoronaEditor、CoronaTests 的受版本控制文件。旧实验快照保留原样。
