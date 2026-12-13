# 集成测试与运行时构建

`tests/integration/` 下原本唯一的手动冒烟（从 Web 侧驱动真实 CEF 窗口的 `web_messages_cef_smoke.mjs`）
已随 Web 接口一起删除（`959577cf refactor(ui)!`）。现在集成覆盖全部由 ctest 驱动，构建与运行方式见
[tests/README.md](../tests/README.md)；CEF 与呈现相关的用例只在 `CORONA_ENABLE_CEF` 打开时构建，
其中 `tests/integration/` 的用例包括 `corona_ui_multisurface_smoke`、启动配置部署与 vision 系列。

## 构建 examples 运行时

```powershell
$env:PATH = "C:\Users\<user>\miniconda3\envs\coronaengine-dev;C:\Users\<user>\miniconda3\envs\coronaengine-dev\Scripts;C:\Users\<user>\miniconda3\envs\coronaengine-dev\Library\bin;$env:PATH"
python build_tools/dev.py build --target-family examples --configuration RelWithDebInfo corona_engine
```

输出目录（下文简称 `<runtime>`）：

```
build/conan/examples/relwithdebinfo/examples/engine/RelWithDebInfo
```

这个目标的 POST_BUILD 负责部署运行所需的全部载荷，**不要手工复制 DLL**：

- CEF：`libcef.dll`、`chrome_elf.dll`、GL/编译相关 DLL、`v8_context_snapshot.bin`、`Resources/*`（`locales/`、`*.pak`、`icudtl.dat`）
- 目标自身链接的共享库：TBB、FFmpeg、Vulkan 加载器等
- vision 插件、slang 运行时、`CabbageEditor/` 编辑器资源（含构建好的 `Frontend/dist`）
- 嵌入式 Python 运行时（归档服务依赖它）

前端依赖用项目自己的锁文件安装：`pnpm install --frozen-lockfile` 后 `pnpm run build`。
不要退回 `npm install`：它按 semver 重新解析依赖，同一份源码两次构建可能得到不同的 Vue/Vite，
打包页面会因此改变行为。`vulkan-1.dll` 取引擎构建时使用的那一份，不取 CEF 自带的副本。

## 常见故障

| 现象 | 原因与处理 |
|---|---|
| 引擎立刻退出，返回码 `3221225781`（0xC0000135） | 运行时目录缺 DLL。用上面的构建重新部署，而不是手工复制；若刚改过 CMake，确认 `corona_install_cef_runtime` 与 `corona_copy_target_runtime_dlls` 被调用 |
