# 开发工具

以下命令在仓库根目录的 PowerShell 中运行。引擎构建入口见 [build_tools/dev.py](../../build_tools/dev.py)。

## 场景资源

双击 [download_mitsuba_scenes.cmd](download_mitsuba_scenes.cmd) 下载 Mitsuba 场景到 `.workspace/downloads/mitsuba/`。
它调用 [PowerShell 脚本](download_mitsuba_scenes.ps1) 和 `curl.exe`，中断后可重新运行以续传。
用 `-DestinationDirectory` 指定下载目录，或用 `-ListOnly` 仅联网列出 ZIP 链接。

```powershell
powershell.exe -NoProfile -File tests/tools/download_mitsuba_scenes.ps1 -ListOnly
```

**旧版批量采集脚本与当前前端不兼容。** [render_mitsuba_scenes.py](render_mitsuba_scenes.py) 的采集流程依赖
`window.cefQuery` 和 `window.coronaBridge`，当前前端使用 `window.coronaNative`。
实验脚本仍可复用其中的 `Session.evaluate`、`confirm_thermal_protection` 和 `read_capture` 等辅助接口。

## 检查本机前端

[vision_frontend_probe.py](vision_frontend_probe.py) 通过 CEF 调试端口读取页面、模拟点击、执行 JavaScript 或截图。
仅为本次测试设置 `CORONA_CEF_REMOTE_DEBUG_PORT=9222`，从可执行文件所在目录启动引擎。
确认该端口上只有一个页面，且 URL 包含 `/CabbageEditor/Frontend/`。
然后在装有 `websocket-client` 的 Python 环境中运行以下命令读取页面文本。

```powershell
python tests/tools/vision_frontend_probe.py --port 9222 --text
```

## SDF 查询与骨骼更新

[sdf_wavefront](sdf_wavefront/README.md) 保存 GI 分阶段查询、蒙皮提交与局部场构建实验。
可离线生成 Slang 阶段并检查补丁，默认构建不启用这些实验。

## 实验清理

将可丢弃的采样和诊断文件放在实验的 `scratch/` 中。报告、最终图像、指标和报告引用的资源放在其外，复用的基准放在 `baseline/`。
确认采集进程已退出、分析完成且结果已写入后，调用 [finalize_experiment.py](finalize_experiment.py)。
命令只接受 `.workspace/experiments/` 的直接子目录，默认删除该实验的整个 `scratch/`。

```powershell
python tests/tools/finalize_experiment.py ".workspace/experiments/<实验名>" "<报告相对路径>"
```

报告路径相对于实验目录，文件须存在且非空。JSON 报告含 `"complete": false` 时会拒绝清理。
失败、中断或待续跑的实验保留诊断文件。可复用脚本在成功结束时调用
`tests.tools.finalize_experiment.finalize(output, report)`，传入实验目录和报告文件的 `Path`。
