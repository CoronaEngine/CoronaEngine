# 编辑器前端重设计 实现计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use subagent-driven-development (recommended) or executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 按 `docs/editor-frontend-redesign-design.md` 把 `CoronaEditor/editor/Frontend` 重做成 Unity 6 风单窗口编辑器（左层级 / 中视口 / 右检查器 / 底栏），蓝图模式改为三栏 + 底部代码面板，功能零增删。

**Architecture:** 样式拆成 `src/styles/` 下一组只负责一件事的 CSS 文件（令牌 / 基础 / 骨架 / 检查器 / 蓝图 / 启动页），由 `styles/index.css` 汇总导入；组件只挂类名。`App.vue` 的模板重排为五区网格，`ProjectBar` 降级为顶栏里的按钮组并把状态文案 emit 给底栏；`dockMode` 自动开窗逻辑移除，原生面板改由 `☰ 面板` 菜单按需创建。蓝图面板保持全部脚本逻辑，只重排模板并把 `CodePreview` 从绝对覆盖层改为底部布局子项。

**Tech Stack:** Vue 3.5 `<script setup>`、TypeScript、Vue Flow 1.48、Vite 5.4、Vitest 2.1（happy-dom）、pnpm。

**Spec:** `docs/editor-frontend-redesign-design.md`

## Global Constraints

- 只改 `CoronaEditor/editor/Frontend`；引擎仓库与 `corona.ts` 桥接方法、`blueprint/*` 逻辑、`tests/` 下的既有测试一律不动。
- 设计令牌取值以 Spec 第 3 节为准（`--c-app:#282828`、`--c-panel:#303030`、`--c-accent:#4a86d8` 等），组件里不得出现硬编码颜色。
- 尺寸：顶栏 34px、底栏 22px、面板标题 26px、行高与控件 22px、左栏 248px、右栏 300px、蓝图左 240px / 右 290px、代码面板占中间区 55%。
- `html`、`body`、`#app` 与中间视口区必须保持 `background: transparent`。
- 全部界面文案沿用现有中文措辞；不新增功能、不删功能（Spec 第 8 节 100 项清单为准）。
- 不引入新依赖；不新建图标资源（按钮用 `＋ ↻ × ☰` 文字符号）。
- 每个提交前 `pnpm exec vue-tsc --noEmit` 与 `pnpm exec vite build` 必须通过；`pnpm exec vitest run` 保持 62 个既有测试全绿。
- 工作目录：`D:\project\CoronaEngine\CoronaEditor\editor\Frontend`；提交在 `CoronaEditor` 仓库的 `feat/system-wiring` 分支，提交信息前缀 `feat(editor):` 或 `refactor(editor):`。

## Review Focus

1. **无桥接运行**：普通浏览器直接打开构建产物时只显示启动页 + 「coronaNative 未注入」提示，不抛 any 异常、不出现空白编辑器骨架。
2. **外部改动场景**：场景/Actor 被引擎或 MCP 删掉后刷新，选中态自动收敛，不残留已失效 id、不抛错。
3. **窄窗口**：1120px 及以下时左右栏不把视口挤到不可用，不出现文字竖排或横向滚动条。
4. **代码面板开合**：蓝图模式反复打开/关闭代码面板后，Vue Flow 画布不空白、坐标与 fitView 仍正确。
5. **输入框抢键**：在任意输入框/下拉里按 W/A/S/D 不移动相机。

## Task 1: 共享文案工具去重

**Files:**
- Create: `src/ui/labels.ts`, `src/ui/errors.ts`
- Test: `src/ui/labels.test.ts`, `src/ui/errors.test.ts`
- Modify: `src/components/StartPage.vue`（删除本地 `describe`）、`src/components/ProjectBar.vue`（同上）、`src/components/OutlinerPanel.vue`（删除本地 `ASSET_LABELS` / `assetLabel`）

**Interfaces:**
- Produces: `assetStateLabel(state: string): string`；`describeError(reason: unknown): string`；`errorText(reason: unknown): string`（带业务 `code` 时返回 `` `${code}：${message}` ``）

- [ ] **Step 1: 写失败测试**

```ts
// src/ui/labels.test.ts
import { describe, expect, it } from 'vitest'
import { assetStateLabel } from './labels'

describe('assetStateLabel', () => {
  it('maps the four engine states to Chinese', () => {
    expect(assetStateLabel('queued')).toBe('排队中')
    expect(assetStateLabel('loading')).toBe('加载中')
    expect(assetStateLabel('ready')).toBe('已就绪')
    expect(assetStateLabel('failed')).toBe('加载失败')
  })
  it('falls back to the raw value', () => {
    expect(assetStateLabel('weird')).toBe('weird')
  })
})
```

```ts
// src/ui/errors.test.ts
import { describe, expect, it } from 'vitest'
import { describeError, errorText } from './errors'

describe('describeError', () => {
  it('reads message from Error and from {message}', () => {
    expect(describeError(new Error('x'))).toBe('x')
    expect(describeError({ message: 'y' })).toBe('y')
    expect(describeError(42)).toBe('42')
  })
})

describe('errorText', () => {
  it('prefixes the business code when present', () => {
    expect(errorText({ code: 'E_BAD', message: '坏了' })).toBe('E_BAD：坏了')
    expect(errorText(new Error('坏了'))).toBe('坏了')
  })
})
```

- [ ] **Step 2: 跑测试确认失败**

Run: `pnpm exec vitest run src/ui`
Expected: FAIL，`Cannot find module './labels'`

- [ ] **Step 3: 实现两个模块**

`labels.ts` 用 `Record<string,string>` 映射四态 + 未知回退原值。
`errors.ts`：`describeError` 先取 `instanceof Error` 的 `message`，再取对象上的 `message`，否则 `String(reason)`；`errorText` 读 `code` 后拼前缀。

- [ ] **Step 4: 三个组件改用共享实现**

`StartPage.vue` / `ProjectBar.vue` 的 `describe()` 删除，改调用 `errorText`（ProjectBar 本来就要拼 code）与 `describeError`；`OutlinerPanel.vue` 的 `assetLabel` 改调用 `assetStateLabel`。

- [ ] **Step 5: 验证并提交**

Run: `pnpm exec vitest run src/ui && pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 新测试通过、类型与构建通过。

```bash
git add src/ui src/components/StartPage.vue src/components/ProjectBar.vue src/components/OutlinerPanel.vue
git commit -m "refactor(editor): share asset labels and error text helpers"
```

## Task 2: 设计令牌、基础样式与开发预览桥

**Files:**
- Create: `src/styles/tokens.css`, `src/styles/base.css`, `src/styles/index.css`
- Create: `dev/preview.html`, `src/dev/mockNative.ts`
- Modify: `src/main.ts`（导入 `./styles/index.css`，暂保留 `./styles.css`）

**Interfaces:**
- Produces: 全部 `--c-*` / `--h-*` / `--w-*` / `--r-*` / `--font-*` 变量（值见 Spec 第 3 节）；`installMockBridge(): void`（模块加载即执行）；`window.coronaNative` 假实现。

- [ ] **Step 1: 写令牌与基础层**

`tokens.css`：`:root` 变量逐条照 Spec 第 3 节；`base.css`：`*{box-sizing:border-box}`、`html/body/#app` 透明与 100vh、字体、`scrollbar` 10px 方块、`::selection` 主色、`input/button` 继承字体、`tabular-nums` 工具类。

- [ ] **Step 2: 写 mock 桥**

`src/dev/mockNative.ts` 安装 `window.coronaNative`，实现 `corona.ts` 用到的方法：
`engine.info`、`editor.signal`/`editor.results`（`project.create|open|save|close|import` 同步返回 `{scene:1,name:'MyProject'}`）、`editor.pick_path`（返回 `null`）、`editor.create_panel`（空实现）、`scene.list/create`、`actor.list/create/info/set_transform/set_name/set_materials/mechanics/set_mechanics`、`camera.list/create/set_pose/set_view/set_active/vision/set_vision`、`scene.play_sound/stop_sound/sound_count`、`scene.request_screenshot/screenshot_state`、`model.import/state/release`。
种子数据：1 个场景 `main`、3 个 Actor（`Wolf` ready / `Ground` ready / `Cube` loading）、1 个活动相机 `camera #1`；`actor.info` 返回带 `bounds`、`materials`、`mechanics` 的完整对象；`blueprint.*` 故意不实现（蓝图存储自动回退 localStorage）。
`?mock=1` 时把一份蓝图文档写入 `localStorage['corona.blueprints.v2']`（`createNode('on_start')`、`createNode('play_sound')`、`createNode('set_transform')` 组合成图）。
`?auto=1` 时在 DOMContentLoaded 后 300ms 依次尝试点击 `[data-action="start-create"]`、`.start-page button.primary`、`.start .btn-primary`；`?mode=blueprint` 时进入编辑器后再点击 `[data-action="mode-blueprint"]` 与 `[data-action="compile"]`。
另需实现 `actor.destroy`（供验收时模拟外部删除）。

- [ ] **Step 3: 写预览入口**

`dev/preview.html`：`<div id="app">` + `<script type="module" src="/src/dev/mockNative.ts">` + `<script type="module" src="/src/main.ts">`，标题「Corona Editor Preview」。

- [ ] **Step 4: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 通过（mock 未进生产包，`dist/` 无 dev 产物）。
Run: `pnpm exec vite --port 5199 --strictPort`（后台）后打开 `http://localhost:5199/dev/preview.html?mock=1&auto=1`
Expected: 进入旧版编辑器界面（样式未切换，属预期）。

- [ ] **Step 5: 提交**

```bash
git add src/styles src/dev dev/preview.html src/main.ts
git commit -m "feat(editor): add design tokens and a dev preview bridge"
```

## Task 3: 应用骨架与顶栏、底栏

**Files:**
- Create: `src/styles/chrome.css`（顶栏 / 底栏 / 五区网格 / 视口浮层）
- Modify: `src/App.vue`（模板重排；删除 `dockMode` 与自动开窗）、`src/components/ProjectBar.vue`（改为顶栏按钮组 + `status` 事件）、`src/styles/index.css`、`src/main.ts`、删除 `src/styles.css`

**Interfaces:**
- Consumes: `describeError` / `errorText`（Task 1）、CSS 变量（Task 2）
- Produces: `.app-shell`、`.topbar`、`.topbar__brand`、`.topbar__project`、`.topbar__actions`、`.topbar__modes`、`.topbar__scene`、`.topbar__menu`、`.topbar__diag`、`.workspace`、`.dock--left`、`.dock--right`、`.viewport`、`.viewport__chip`、`.viewport__hint`、`.statusbar`；`ProjectBar` 事件 `status: { tone: 'info'|'error'|'success'; text: string }`

- [ ] **Step 1: 写 chrome.css**

五区网格：`.app-shell{display:grid;grid-template-rows:var(--h-topbar) 1fr var(--h-status);height:100vh}`；`.workspace{display:grid;grid-template-columns:var(--w-left) minmax(0,1fr) var(--w-right)}`，中间 `.viewport` 透明；顶栏与底栏为 `--c-panel` 背景带 1px `--c-line` 分隔；`data-action` 的按钮样式统一走按钮类。

- [ ] **Step 2: ProjectBar 改造**

模板外层由 `.project-bar` 改为 `.topbar__actions`（按钮同序：打开项目 / 导入场景 / 保存 / 关闭 + 项目名胶囊 + 诊断徽标），删除自身 `position:fixed` 与 scoped 样式；`run()` 中把 `status.value`/`error.value` 改为 `emit('status', {tone, text})`，本地不再渲染文案。

- [ ] **Step 3: App.vue 模板重排**

替换 `<header class="topbar">` + `<ProjectBar>` + `.workspace` 为：`.app-shell > .topbar（品牌/项目名/ProjectBar 按钮组/模式页签/场景名/☰ 面板/诊断）`、`.workspace > .dock--left（临时占位）+ .viewport（`.viewport__chip`「场景 · 透视」+ 未选场景时的 `.viewport__hint`）+ .dock--right（临时占位）`、`.statusbar`（场景 · Actor 数 · 选中 · 瞬时状态 · 模式 · 操作提示「右键转头 · WASD/QE 移动 · 滚轮推拉 · 双击聚焦」）。
脚本改动仅三处：新增 `statusText`/`statusTone` ref 与 `onStatus` 处理；删除 `dockMode`/`openDockPanels`/自动调用；`openPanel(kind)` 保留备用。模式页签补 `data-action="mode-scene"` / `data-action="mode-blueprint"`；`☰ 面板` 按钮本任务只占位（弹出菜单在 Task 9）。

- [ ] **Step 4: 切样式、删旧文件**

`main.ts` 改导入 `./styles/index.css`；`index.css` 追加 `@import './chrome.css';`；删除 `src/styles.css`。

- [ ] **Step 5: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 通过；CSS 产物文件名变化。
Run: 刷新 `http://localhost:5199/dev/preview.html?mock=1&auto=1`，headless Chrome 截图 1600×1000
Expected: 34px 顶栏含品牌/项目名/四个文件操作/模式页签/场景名/☰；22px 底栏含场景、Actor 数、模式、状态；中间为空的透明区（左右栏仍是占位块）。

- [ ] **Step 6: 提交**

```bash
git add src/App.vue src/components/ProjectBar.vue src/styles src/main.ts
git rm src/styles.css
git commit -m "feat(editor): rebuild the editor shell with a single top bar"
```

## Task 4: 左栏「层级」

**Files:**
- Create: `src/styles/dock.css`
- Modify: `src/App.vue`（左栏模板与 `C10/C12` 导入流程）、`src/styles/index.css`

**Interfaces:**
- Produces: `.dock`、`.dock__head`、`.dock__group`、`.dock__group-head`、`.dock__actions`、`.dock__body`、`.row`、`.row--selected`、`.row__meta`、`.badge`、`.icon-btn`、`.empty`

- [ ] **Step 1: 写 dock.css**

面板标题 26px（`--c-panel` 底、底部 1px `--c-line`）；分组标题 20px 小字 + 右侧图标按钮；行 22px、悬停 `--c-hover`、选中 `--c-selected` + 左侧 2px 主色条；`.row__meta` 右对齐 9.5px 弱色。

- [ ] **Step 2: App.vue 左栏模板**

`.dock--left > .dock__head（标题「层级」）> .dock__group（场景）+ .dock__group（Actor）`；
场景组：`＋`（`createScene`）、`↻`（`refreshScenes`）、`#id` 行；
Actor 组：`＋`（`createActor`）、`导入`（`pickPath('选择模型并创建 Actor','*.fbx,*.glb,*.obj')` → `importModelAndCreateActor`）、`↻`（`refreshActors`）、资产状态用 `assetStateLabel`；
行点击 `selectActor`，双击 `focusActor`；导入中显示「导入中…」行、失败显示错误条。

- [ ] **Step 3: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 通过。
Run: 预览页截图 1600×1000
Expected: 左栏 248px，场景 `main #1` 选中态、三个 Actor 行带「已就绪/加载中」标签，标题右侧四个图标按钮。

- [ ] **Step 4: 提交**

```bash
git add src/App.vue src/styles/dock.css src/styles/index.css
git commit -m "feat(editor): add the hierarchy dock"
```

## Task 5: 检查器外壳与相机、音频、资产页

**Files:**
- Create: `src/styles/inspector.css`
- Modify: `src/components/CameraPanel.vue`、`src/components/AudioPanel.vue`、`src/components/AssetPanel.vue`（模板挂新类名）、`src/App.vue`（右栏页签）、`src/styles/index.css`

**Interfaces:**
- Produces: `.inspector`、`.tabs`、`.tabs__item`、`.tabs__item--active`、`.section`、`.section__title`、`.field`、`.field__label`、`.axis`、`.axis__key`、`.btn`、`.btn--primary`、`.btn--danger`、`.input`、`.select`、`.checkbox`、`.banner`、`.hint`

- [ ] **Step 1: 写 inspector.css**

按 Spec 第 7 节：页签 26px 横排（active 用 `--c-sunken` + 上边框主色）；`.field` 为 40px 标签 + 3 等宽列网格；`.axis` 用 `display:flex` 包 `--c-sunken` 输入框并在内部放 `.axis__key`；`.banner` 用 `#3a2026` 底 / `#7a3d48` 边框 / `#ffb3bd` 字。

- [ ] **Step 2: 三个面板挂类名**

`CameraPanel`：相机列表（`.row` + active 徽标）、位置/FOV 两行 `.field`、渲染下拉 + 应用、降噪复选、截图行、底部 `.btn` 组。
`AudioPanel`：路径、音量 + 循环 + 空间、按钮组、状态 `.hint`。
`AssetPanel`：路径 + 导入按钮 + 状态。
三处 `style="..."` 内联样式全部移入 CSS 类；脚本不改。

- [ ] **Step 3: App.vue 右栏**

`.dock--right > .inspector > .tabs（相机/音频/资产/Actor）+ .inspector__body`；页签点击设 `propertyTab`；空状态 `.empty`。

- [ ] **Step 4: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 通过。
Run: 预览页切到三个页签各截一图
Expected: 页签横排；表单行标签列 40px、数值框带 `X/Y/Z` 前缀；无残留圆角卡片或渐变。

- [ ] **Step 5: 提交**

```bash
git add src/components/CameraPanel.vue src/components/AudioPanel.vue src/components/AssetPanel.vue src/App.vue src/styles/inspector.css src/styles/index.css
git commit -m "feat(editor): restyle the inspector and its first three pages"
```

## Task 6: 检查器 Actor 页与材质

**Files:**
- Modify: `src/components/PropertiesPanel.vue`、`src/components/MaterialPanel.vue`、`src/styles/inspector.css`

**Interfaces:**
- Consumes: Task 5 的全部类名
- Produces: `.object-head`、`.object-head__type`、`.object-head__name`

- [ ] **Step 1: 重排 PropertiesPanel 模板**

对象标题（`.object-head`：小号类型「模型」+ 名称 13px/700）；`名称` 单行 `.field`；`变换` 分三行（位置/旋转°/缩放），每行三个 `.axis`；`脚部 IK`（末端效应器 / 骨骼链长度 / 阻尼系数 + 清除按钮）；`物理`（刚体类型下拉 / 质量 / 恢复系数 / 阻尼系数 / 线性锁定三项复选 / 角度锁定三项复选）。内联 `style` 删除，`.axis` 前缀样式改由 CSS 提供。

- [ ] **Step 2: 重排 MaterialPanel 模板**

标题「材质」；每个材质一个 `.section`（名称作为 `.section__title`）；基础颜色三个 `.axis` 式数字框；粗糙度、金属度单行；空态提示与「重新读取」按钮。

- [ ] **Step 3: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 通过。
Run: 预览页选中 `Wolf` 后截图
Expected: Actor 页显示对象标题 + 四个分节；旋转值以度显示；复选与输入同一行不换行。

- [ ] **Step 4: 提交**

```bash
git add src/components/PropertiesPanel.vue src/components/MaterialPanel.vue src/styles/inspector.css
git commit -m "feat(editor): restyle the actor inspector pages"
```

## Task 7: 启动页

**Files:**
- Create: `src/styles/start.css`
- Modify: `src/components/StartPage.vue`（模板 + 删除 scoped 样式）、`src/styles/index.css`

**Interfaces:**
- Produces: `.start`、`.start__card`、`.start__brand`、`.start__columns`、`.start__section`、`.start__recent`、`.start__recent-row`、`.btn-primary`（供 Task 2 的 `?auto=1` 选择器使用）

- [ ] **Step 1: 写 start.css**

中性深灰整页（`--c-app`）居中卡片 4px 圆角、1px 描边；两列（左表单 / 右最近项目，430px 固定高度滚动）；输入与按钮复用 inspector.css 的 `.input`/`.btn`；主按钮类名 `btn-primary` 与被点元素一致。

- [ ] **Step 2: 重排 StartPage 模板**

`main.start > section.start__card > header.start__brand（C 方块 + Corona Engine + 副标题）+ .start__columns`；左列两块 `新建项目`/`打开项目`，右列 `最近项目` 列表；错误与无桥接提示用 `.banner`。给「创建并进入」按钮加 `data-action="start-create"`。`<style scoped>` 整块删除。

- [ ] **Step 3: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 通过。
Run: `http://localhost:5199/dev/preview.html`（不带 `mock`）与 `?mock=1` 各截一图
Expected: 不带 mock 时显示启动页 + 无桥接提示条；带 mock 时最近项目为空但表单可用；无渐变与大圆角。

- [ ] **Step 4: 提交**

```bash
git add src/components/StartPage.vue src/styles/start.css src/styles/index.css
git commit -m "feat(editor): restyle the start page as a launcher"
```

## Task 8: 蓝图模式三栏与底部代码面板

**Files:**
- Create: `src/styles/blueprint.css`
- Modify: `src/components/BlueprintPanel.vue`、`src/components/CodePreview.vue`、`src/components/NodeCanvas.vue`、`src/components/nodes/BlueprintNode.vue`、`src/styles/index.css`

**Interfaces:**
- Produces: `.bp`、`.bp__left`、`.bp__main`、`.bp__right`、`.bp__toolbar`、`.bp__canvas`、`.bp__code`（作为 `.bp__main` 的 grid 行，高度 `55%`）、`.bp-node`、`.bp-node__head`、`.bp-node__port`、`.palette`、`.palette__item`、`data-action="compile"` / `data-action="mode-blueprint"`

- [ ] **Step 1: 写 blueprint.css**

`.bp{display:grid;grid-template-columns:var(--w-left-bp) minmax(0,1fr) var(--w-right-bp);grid-template-rows:1fr;height:100%}`；`CodePreview` 打开时 `.bp__main` 变成 `grid-template-rows:1fr 55%`；画布点阵背景 `radial-gradient(#3a3a3a 1px, transparent 1px)`；节点 3px 圆角、分类色标题条、端口圆点按类型着色（exec 白色方块）；Vue Flow 控件与迷你地图换深色。

- [ ] **Step 2: BlueprintPanel 模板重排**

左栏：`.dock__head`+文档列表（`.row` 含名称/时间/`×`）+`.palette`（分类标题 + `.palette__item`）+ 存储后端 `.hint`；
中栏：`.bp__toolbar`（名称输入 + 七个按钮 + 保存状态；编译按钮加 `data-action="compile"`）+ `.bp__canvas`（`NodeCanvas`）+ 条件渲染 `CodePreview`；
右栏：四个 `.section`（生成脚本 / 结构检查 / 对象列表 / 操作提示）+ 删除确认 + 错误条。
脚本逻辑一句不改，仅把编译按钮、场景/蓝图切换按钮补上 `data-action`。

- [ ] **Step 3: CodePreview 改为布局子项**

删除 `.code-preview{position:absolute;inset:0}` 相关，改为 `.bp__code` 容器内的 header + 双列主体（代码 1fr / 问题 240px）；保留 `stale`、`close`、`focus-node` 三个行为。

- [ ] **Step 4: 节点与画布换皮**

`NodeCanvas` 只需样式类替换（画布容器类名不变）；`BlueprintNode` 的 header/body/port 类名对齐 `.bp-node__*`，字面量输入宽 62px、11px。

- [ ] **Step 5: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build && pnpm exec vitest run`
Expected: 全通过（62 个测试不受影响）。
Run: `http://localhost:5199/dev/preview.html?mock=1&auto=1&mode=blueprint` 截图
Expected: 三栏 + 工具栏；代码面板在画布下方占 55%，画布未空白；再点一次编译与关闭后画布仍正常（手动确认 Review Focus 4）。

- [ ] **Step 6: 提交**

```bash
git add src/components/BlueprintPanel.vue src/components/CodePreview.vue src/components/NodeCanvas.vue src/components/nodes/BlueprintNode.vue src/styles/blueprint.css src/styles/index.css
git commit -m "feat(editor): rebuild the blueprint workspace with a bottom code panel"
```

## Task 9: 原生面板页与面板菜单

**Files:**
- Modify: `src/components/PanelPage.vue`、`src/components/OutlinerPanel.vue`、`src/App.vue`（`☰ 面板` 菜单）
- Delete scoped 样式块

**Interfaces:**
- Consumes: `.dock*` / `.inspector*` / `.row` / `.badge` 等全部通用类

- [ ] **Step 1: PanelPage 换皮**

`.panel-page` 用 `--c-app` 背景、10px 内边距、标题 13px/700；空状态与错误条改用 `.empty` / `.banner`；`<style scoped>` 删除。

- [ ] **Step 2: OutlinerPanel 换皮**

与左栏同一套 `.dock__group` / `.row` / `.badge` 类；删除 scoped 样式与本地错误条样式。

- [ ] **Step 3: App.vue 面板菜单**

`☰ 面板` 按钮点击后显示 `.topbar__menu-pop`（`.section` 列表：场景树 / Actor / 相机 / 音频 / 资产），每项调用 `openPanel(kind)` 后关闭；点击外部或按 Esc 关闭。

- [ ] **Step 4: 验证**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build`
Expected: 通过。
Run: 预览页点 `☰` 截图；再打开 `http://localhost:5199/dev/preview.html?mock=1#/Panel/outliner`（mock 下无 `editor.create_panel` 行为，仅验证页面渲染）
Expected: 菜单五项齐全；面板页与页面同色系、无卡通圆角卡片。

- [ ] **Step 5: 提交**

```bash
git add src/components/PanelPage.vue src/components/OutlinerPanel.vue src/App.vue
git commit -m "feat(editor): restyle the native panel pages and add the panel menu"
```

## Task 10: 视觉与功能验收

**Files:**
- Modify: `docs/editor-frontend-redesign-design.md`（如实现与文档有偏差，回写；无偏差则只更新「状态」行）

- [ ] **Step 1: 三张验收截图**

用 headless Chrome 以 1600×1000 截图：场景模式（`?mock=1&auto=1`）、蓝图模式（`?mock=1&auto=1&mode=blueprint`）、启动页（无 mock），与 `.superpowers/brainstorm/editor-ui-redesign/content/` 下的 `layout.html`、`blueprint.html`、`theme.html` 逐块对照。

- [ ] **Step 2: 窄窗口与降级**

1024×768 截图：左右栏不挤压、无横向滚动条、无竖排文字；不带 `mock` 打开时只有启动页 + 提示条（Review Focus 1、3）。

- [ ] **Step 3: 功能清单点测**

按 Spec 第 8 节 A–L 逐项操作一遍：启动页建项目、层级新建/导入/双击聚焦、相机四组操作（含在输入框里按 WASD 不移动相机）、Actor 参数即时应用、材质、蓝图新建/编译/问题跳转/导出导入、跨窗口选择同步（两个标签页）、无桥接降级；另在预览页控制台执行 `coronaNative['actor.destroy'](1, 2)` 后点左栏 `↻`，确认该行消失且选中态收敛。任何一项失败回到对应任务修。

- [ ] **Step 4: 三项命令收尾**

Run: `pnpm exec vue-tsc --noEmit && pnpm exec vite build && pnpm exec vitest run`
Expected: 类型通过；构建通过且 `dist/` 只有 `index.html` 与 `assets/*`；62 个测试全绿。

- [ ] **Step 5: 提交**

```bash
git add -A
git commit -m "test(editor): verify the redesigned frontend end to end"
```

## 交付说明（不在本次范围）

引擎构建通过 Git submodule 把 `CoronaEditor` 固定在主仓库 gitlink 记录的提交上。前端改完后要真正进引擎，还需要：推送分支 → 在 `CoronaEditor/` 检出新提交并在主仓库更新 gitlink（`git add CoronaEditor` 后提交）→ `git submodule update --init --recursive --depth 1`（或 `python build_tools/dev.py editor-sync`）。这一步需要推送权限，等代码验收通过后再单独做。
