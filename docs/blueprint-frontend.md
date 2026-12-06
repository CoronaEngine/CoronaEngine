# 编辑器蓝图前端（节点图）

前端已经落地「蓝图」模式：自由节点图（Vue Flow）、31 个中文节点、场景下多份蓝图文档的
增删改存。引擎侧接口尚未实现，前端用 `localStorage` 回退，页面在普通浏览器里也能开发。

> 早期实现用过 Blockly（积木堆叠），已整体替换为节点图；相关代码不再存在。

- 设计：`docs/superpowers/specs/2026-12-06-blueprint-node-graph-design.md`
- 源码：`CoronaEditor/editor/Frontend/src/blueprint/`

## 界面

顶栏「场景 | 蓝图」切换，模式写进 hash（`#scene` / `#blueprint`）。蓝图模式下：

- 左栏：当前场景的蓝图列表 + 节点库（按分类，可拖入画布或点击放到中央）；
- 中栏：工具条（保存 / 重新载入 / 清空 / 整理视图 / 导出 JSON / 导入 JSON）+ 节点图画布；
- 右栏：结构检查、对象列表刷新、操作提示；
- 滚轮缩放、拖动空白平移、Delete 删除选中；曲线：白色执行线、按类型着色的数据线。

自动保存：图改动 debounce 600ms 写盘；切换文档前先把画布内容取回再保存，避免丢编辑。

## 文档模型

```ts
interface BlueprintNode {
  id: string
  type: string                              // on_start / move_actor / branch / ...
  position: { x: number; y: number }
  fields: Record<string, string | number>   // 固定参数 + 数据输入的字面量
}

interface BlueprintEdge {
  id: string
  source: string; sourcePort: string
  target: string; targetPort: string
}

interface BlueprintGraph { version: number; nodes: BlueprintNode[]; edges: BlueprintEdge[] }

interface BlueprintDocument {
  id: string
  name: string
  scene: number
  updated_at: number
  graph: BlueprintGraph
}
```

端口类型：`exec | number | text | boolean | any`。执行线只能接执行口；数据线要求类型相同
（或任一端是 `any`）；一个输入口只保留一条线。数据输入未连线时用 `fields[端口 id]` 的字面量。

节点清单（31 个，定义见 `src/blueprint/nodes/definitions.ts`）：

| 分类 | 节点 |
|---|---|
| 事件 4 | 当游戏开始、每帧执行、当按下键、当松开键 |
| 动作 10 | 移动对象、设置位置、设置旋转、设置缩放、显示/隐藏、创建对象、删除对象、切换相机、打印日志、延时 |
| 流程 4 | 分支（真/假出口）、重复（循环体/结束）、当条件成立重复、跳出循环 |
| 数学 5 | 数字、四则运算、取整/绝对值、随机整数、随机小数 |
| 逻辑 4 | 比较、与/或、非、真值 |
| 文本 4 | 文本、拼接文本、文本长度、文本包含 |

## 引擎侧要实现的桥接接口

前端在 `src/blueprint/storage.ts` 里按下面四个名字调用 `window.coronaNative`；
**四个方法全部存在才走桥接，缺一个就整体回退 localStorage**。调用同步，失败抛异常即可
（前端捕获后显示在页头，不破坏画布内容）。

| 方法 | 参数 → 返回 |
|---|---|
| `blueprint.list` | `(scene)` → `{ id, name, updated_at }[]` |
| `blueprint.get` | `(scene, id)` → `BlueprintDocument`（不存在时抛异常或返回 `null`） |
| `blueprint.save` | `(scene, id \| null, {name, graph})` → `id`（`null` 表示新建） |
| `blueprint.delete` | `(scene, id)` → `undefined` |

建议实现位置：`src/sdk_bridge/sdk_bridge.cpp` 用现有 `add_typed(...)` 注册，存储落在
项目/场景目录，文件里写整个 `BlueprintDocument`；前端不关心文件名。

localStorage 回退键：`corona.blueprints.v2`，值形如 `{ "<sceneId>": BlueprintDocument[] }`。
旧积木版的 `corona.blueprints.v1` 不再读取。

## 验证

```powershell
cd CoronaEditor/editor/Frontend
npm install
npm run typecheck      # vue-tsc --noEmit
npm run test           # vitest：44 个用例（节点定义、连线规则、往返、检查、存储）
npm run build          # dist；蓝图分块约 250KB，按需加载
```

本地不启动引擎也能看画布：构建后用无头 Chrome 打开 `dist/index.html#blueprint`；
挂一个假的 `window.coronaNative` 可以带数据预览（临时 harness 见 `Cache/make-harness.mjs`，
不进仓库）。
