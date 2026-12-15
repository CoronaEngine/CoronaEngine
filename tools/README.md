# 开发工具

本目录统一存放引擎和 Vision 的开发工具；Vision 源码位于 `src/vision/`。
构建使用根目录的 `build_tools/dev.py`；
复现 CLion 构建使用 `.agents/skills/clion-build-corona-engine/scripts/build.ps1`。

## 已清理的旧流程

- 独立 Vision 构建、单文件编译及临时全量构建入口：绑定旧个人路径或工具链，当前构建入口没有调用。
- 配套后台状态、watchdog 和 timeout 脚本：只服务上述旧构建流程，没有找到保留代码中的调用。
- 旧一键验证与测试批处理入口：假定 Vision 自带构建目录，或依赖已移除的 `src/ocarina`。
- 旧格式检查入口：把仓库相对路径再次拼到 `vision/` 下，会漏检修改文件。
- 旧行数统计：依赖当前工作目录并统计已移除的 Ocarina/Python 布局。

清理前核对了仓库受版本控制的代码和文档、本地技能与 IDE 配置、实验脚本，
以及 Horizon、CoronaEditor、CoronaTests 的受版本控制文件。旧实验快照保留原样。
