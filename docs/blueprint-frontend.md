# 编辑器蓝图前端（Blockly）

前端已经落地「蓝图」模式：Blockly 画布、7 类中文积木（32 块）、场景下多份蓝图文档的
增删改存。引擎侧接口尚未实现，前端用 `localStorage` 回退，页面在普通浏览器里也能开发。

- 设计：`docs/superpowers/specs/2026-12-06-editor-blueprint-frontend-design.md`
- 计划：`docs/superpowers/plans/2026-12-06-editor-blueprint-frontend.md`
- 源码：`CoronaEditor/editor/Frontend/src/blueprint/`

## 界面

顶栏「场景 | 蓝图」切换，模式写进 hash（`#scene` / `#blueprint`）。蓝图模式下：

- 左栏：当前场景的蓝图列表（新建 / 删除 / 切换）；
- 中栏：工具条（保存 / 重新载入 / 清空 / 导出 JSON / 导入 JSON）+ Blockly 画布；
- 右栏：结构检查、对象列表刷新、存储后端提示。

自动保存：画布改动 debounce 600ms 写盘；切换文档前会先把未保存内容落盘。

## 文档模型

```ts
interface BlueprintSummary { id: string; name: string; updated_at: number }

interface BlueprintDocument extends BlueprintSummary {
  scene: number                    // 场景句柄
  blocks: Record<string, unknown>  // Blockly serialization JSON
}
```

`blocks` 就是 `Blockly.serialization.workspaces.save()` 的产物（顶层形如
`{ blocks: { languageVersion: 0, blocks: [...] }, variables: [...] }`），引擎只存不解析，
交给蓝图编译器时原样取用即可。结构检查在 `documents.ts`，只判断「没有事件积木」和
「引用了不存在的 actor」。

## 引擎侧要实现的桥接接口

前端在 `src/blueprint/storage.ts` 里按下面四个名字调用 `window.coronaNative`；
**四个方法全部存在才走桥接，缺一个就整体回退 localStorage**。调用同步，失败抛异常即可
（前端捕获后显示在页头，不破坏画布内容）。

| 方法 | 参数 → 返回 |
|---|---|
| `blueprint.list` | `(scene)` → `BlueprintSummary[]` |
| `blueprint.get` | `(scene, id)` → `BlueprintDocument`（不存在时抛异常或返回 `null`） |
| `blueprint.save` | `(scene, id \| null, {name, blocks})` → `id`（`null` 表示新建） |
| `blueprint.delete` | `(scene, id)` → `undefined` |

建议的实现位置：`src/sdk_bridge/sdk_bridge.cpp` 里用现有 `add_typed(...)` 注册，存储落在
项目/场景目录（与 `embedded_python/archive` 的 `scene.ini` 同级即可），文件里写整个
`BlueprintDocument`。前端不关心文件名。

localStorage 回退键：`corona.blueprints.v1`，值形如 `{ "<sceneId>": BlueprintDocument[] }`。

## 积木清单

| 分类 | 块 |
|---|---|
| 事件 | 当游戏开始、每帧执行、当按下键、当松开键 |
| 动作 | 移动、设置位置/旋转/缩放、显示隐藏、创建、删除、切换相机、打印日志、延时 |
| 流程 | 如果、如果否则、重复 N 次、当条件成立重复、跳出循环 |
| 数学 | 数字、四则运算、取整绝对值、随机整数、随机小数 |
| 逻辑 | 比较、与或、非、真值 |
| 文本 | 文本、拼接、长度、包含 |
| 变量 / 函数 | Blockly 原生分类 |

积木 ID 统一 `bp_` 前缀，中文名与分类颜色见 `src/blueprint/catalog.ts`。actor 与相机是
动态下拉（`fields.ACTOR` / `fields.CAMERA` 存 id 字符串），目标被删除时保留 `#id`。

## 验证

```powershell
cd CoronaEditor/editor/Frontend
npm install
npm run typecheck      # vue-tsc --noEmit
npm run test           # vitest：文档/存储/积木注册与序列化往返，34 个用例
npm run build          # dist 与 dist/blockly/media
```

本地不启动引擎也能看画布：构建后用无头 Chrome 打开 `dist/index.html#blueprint`；
挂一个假的 `window.coronaNative` 可以带数据预览（见提交时的临时 harness）。
