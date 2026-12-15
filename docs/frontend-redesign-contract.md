# 前端重建约定

旧前端（`CoronaEditor/editor/Frontend`）已整体删除。新的前端从这里开始，**不需要兼容任何旧
页面、旧 JS 或旧 V8 接口**。引擎侧已经备好的东西只有一层：`window.coronaNative`。

## 引擎提供了什么

宿主调用 `Corona::Sdk::Bridge::install()` 后，页面里可用 `window.coronaNative`：

```js
const scene = coronaNative['scene.create']('main');
const actor = coronaNative['actor.create'](scene, {
  name: 'box',
  transform: { position: [1, 2, 3] },
});
```

- 全部方法名与参数见 `docs/cef-dynamic-bridge.md` 的「场景 SDK 接口」表（49 个）；
- 调用**同步**，异常用 `try/catch` 捕获；
- 结构化参数直接传 JS 对象；返回值已是解析后的对象；
- 句柄（scene/actor/camera/model）都是小整数；
- 回调运行在引擎主线程，长操作会卡帧——重活交给 Worker 或分批。

## 前端需要遵守的约束

| 约束 | 原因 |
|---|---|
| 通过 `file://` 加载（CEF 已开 `allow-file-access-from-files`） | 当前发行方式不开本地服务器 |
| 不要依赖 `window.location` 路由 | `file://` 下 history 路由不可用；用 hash 路由 |
| 首屏不要阻塞在模型导入上 | `actor.create` 需要模型 `ready`，先加载再建 actor |
| 读取资产状态前至少等一帧 | 结构命令要等 DAG 结算 |

## 目录约定

```
CoronaEditor/editor/Frontend/
  package.json          # 构建脚本：npm run build → dist/
  index.html
  src/                  # 页面与逻辑
```

构建会通过 `build_tools/cmake/corona_editor.cmake` 调用 `editor_copy_and_build.py`：
`Frontend/package.json` 存在即启用 Vite 构建，产物复制到 `CabbageEditor/Frontend`。文件不存在
时编辑器 UI 构建自动跳过（当前状态），不影响引擎与 SDK 的构建。

## 建议的最小骨架

1. **状态层**：一个 `corona.ts` 封装 `window.coronaNative`，把字符串键的方法包成类型化函数；
2. **场景树**：`scene.list` / `actor.list` 渲染，选中后调 `actor.info`；
3. **属性面板**：`transform` / `visible` / `materials` 双向绑定，写入用 `set_*`；
4. **资产面板**：`model.import` + 轮询 `model.state`，就绪后 `actor.create`（`geometry.model_id`）；
5. **视口**：相机用 `camera.create` / `camera.set_active`，视口尺寸走 `camera.set_view`。

## 还没接的东西

- 事件推送（资产就绪、场景变化）尚未实现——当前只能轮询；
- 编辑器服务（`editor_api`）随旧前端一起删除，新前端通过 `coronaNative` 直连 SDK；
- 撤销/重做、序列化、多用户同步不在这一层，需要单独设计。

## 工作区固定（重要）

`CoronaEditor` 是独立仓库，并以 Git submodule 位于 `CoronaEditor/`；主仓库的 gitlink 把它
**固定到一个提交**，仓库地址、路径和 `shallow = true` 记录在 `.gitmodules` 中。
构建会复制并 Vite 构建它。

引擎的配置/构建会运行 `git submodule update --init --recursive --depth 1`，把子模块更新到
gitlink 记录的提交。切换受普通 Git checkout 保护：不冲突的本地修改会保留，可能被覆盖的修改会被
拒绝而不是强制覆盖，未提交到 gitlink 的本地分支不会被构建采用。因此新前端的开发流程是：

1. 在 `CoronaEditor/` 子模块的独立分支上开发；
2. 在该子模块提交并推送分支到远端；
3. 在 `CoronaEditor/` 检出新提交，然后在主仓库 `git add CoronaEditor` 并提交新的 gitlink；
4. 运行 `git submodule update --init --recursive --depth 1`（或 `python build_tools/dev.py editor-sync`），
   之后引擎构建使用新前端。

在主仓库提交 gitlink 之前，构建仍使用 gitlink 指向的提交；本地分支只存在于开发机上，不会被构建采用。
