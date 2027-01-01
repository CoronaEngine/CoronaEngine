# WolfDemo · 松林寻星

使用已有的狼模型和自制低多边形松林，演示如何用两张编辑器蓝图完成角色控制、动画切换与任务。游戏脚本由蓝图编译生成，界面继续使用 ui/index.html。

## 玩法

- 第一次按 WASD 开始 60 秒游戏计时。按住 Shift 奔跑，Space 跳跃。移动鼠标旋转镜头，狼的正面跟随镜头的水平朝向。抬头、低头只改变视角。横移和后退时狼仍朝镜头前方。
- 小地图白色箭头表示狼的实际朝向。接近长老时，转动镜头面向长老，等狼转身后按 E。地图和菜单打开期间可以自由操作鼠标。
- 靠近西坡、北岭、东坡的金色星晶即可拾取，顺序不限。小地图上方是北方，绿色圆点是长老。
- 收齐三枚后走到长老面前，面向长老按 E。超时或成功后都可以重开。
- 默认指引最近的未收集星晶，导航箭头随相机转向，显示水平直线距离。集齐后自动指向长老。小地图的白色圆环标出当前目标。
- M 展开寻星图，鼠标左键点击星晶定位，滚轮切换目标，右键或 M 返回。展开地图时仍可移动，计时继续。1、2、3 分别追踪西坡、北岭、东坡，0 恢复自动指引。存档保留指定的目标。
- Esc 暂停、保存、读取、重开或退出。G 切换位置、视角、脚本数、UI FPS 和输入诊断。面板显示物理键、逻辑键、修饰键、鼠标模式、移动量、滚轮、原生队列峰值、合并与丢弃计数、排队与脚本输入耗时。UI FPS 只衡量页面刷新。
- 计时沿用游戏脚本的 dt，暂停不计时。树木、地表和星晶使用 phantom，场景边缘没有空气墙。

## 运行

在仓库根目录使用已部署最新 Python 宿主的 Release 构建。其他配置可更换 --engine 路径。

```powershell
python build_tools/run_game.py --engine build/examples/release/src/Release --project tests/fixtures/wolf_demo
```

## 回归检查

```powershell
python -m pytest tests/embedded_python/test_wolf_demo.py tests/embedded_python/test_game_controller.py -q
python tests/tools/wolf_smoke.py build/examples/release/src/Release/corona_engine.exe
python tests/tools/wolf_smoke.py build/examples/release/src/Release/corona_engine.exe --script-input
```

第一条使用模拟场景与可控时钟，验证拾取去重、提前交付、存读档、暂停、超时、胜利、重开及导出资源。
第二条要求图形环境和 Vulkan 驱动。它在 build 下创建项目副本，隔离存档，等待资源加载，验证水平转动镜头后角色物理朝向跟随镜头，再验证 M 展开、点击追踪和收集后取消标记，再注入 W 验证原生移动，
再用控制器恢复接口定位至各检查点，验证原生触发器、存读档、再次拾取和 E 键交付。成功输出 WolfDemo passed 后退出。
第三条在临时副本中关闭默认控制器，使用公开接口注入 Esc 按下和释放，录制并从 JSON 逐帧回放。还会检查队列统计、修饰键快照、系统和自定义光标请求，以及视口坐标换算。按键和移动使用脚本注入，光标的实际外观需要人工确认。
这条路线使用注入事件，不验证实体键盘和鼠标、完整走位及画面质量。

手动检查时，先到长老处按 E，确认无法提前获胜。收集一枚并保存，再拾取另一枚后读档，应恢复为一枚，
另外两枚在场景和地图上重新出现。再次完成任务并重开，检查初始计时与三枚星晶全部复位。

| 检查点 | X | Z |
|---|---:|---:|
| 出发点 | 0 | 0 |
| 西坡 | -6 | 5 |
| 北岭 | 0 | 12 |
| 东坡 | 6 | 5 |
| 长老前方 | 0 | 16 |

## 修改示例

- 在蓝图编辑器中修改两张图并保存。同名 Python 文件由编辑器生成。回归测试逐个重新编译文档、比对源码和摘要，防止手改生成文件产生偏差。
- [Wolf Demo](blueprints/bp-demo-000001.json) 从「控制器更新前」连接到「更新控制器」，传入帧间隔和经过鼠标模式过滤的视角增量。移动与相机参数来自 game.json。角色就绪后，根据 WASD 与 Shift 切换待机、行走和奔跑。修改移动键绑定时也需要同步调整动画和计时的按键节点。
- [星晶任务与地图](blueprints/bp-demo-000002.json) 通过「更新任务」「切换地图」「选择」「同步」等广播组织事件流。公开变量 collected、remaining、running、tracked 分别保存拾取位图、剩余时间、计时状态和导航目标。下划线开头的变量只在当前会话生效。
- 从手写脚本版本升级时，请移除旧项目中的 blueprints/quest.py，避免重复处理输入与任务。旧版存档以 quest 为变量分组，新版使用 bp-demo-000002，旧任务进度需要重新开始。
- game.json 中的 interactables 仅允许长老接收 E 键交互。省略此字段保留原有全场景选择行为。
- ui/index.html 由项目和发布包共用。修改具体检查点时请同步更新原生测试路线。

## Package

First build the Player Runtime (once per engine version), then export this
project onto it. The exporter also accepts the runtime ZIP directly.

```powershell
cmake --build --preset examples-relwithdebinfo --parallel 12 --target package-player
.venv\Scripts\python build_tools/export_game.py `
  --project tests/fixtures/wolf_demo `
  --runtime build/examples/relwithdebinfo/dist/CoronaEngine-Player-0.5.0-win64.zip `
  --out build/game/WolfDemo-0.5.0-win64 --version 0.5.0 --zip
```

Then run `build/game/WolfDemo-0.5.0-win64/启动游戏.cmd`. Saves and logs are
written to the user data directory (`%LOCALAPPDATA%\CoronaEngine\Games\<project id>`
on Windows), not into the package.

Test the exported Player with its own game files:

```powershell
python tests/tools/wolf_smoke.py build/game/WolfDemo-0.5.0-win64/corona_engine.exe --project build/game/WolfDemo-0.5.0-win64/game
```
