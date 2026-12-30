# WolfDemo · 松林寻星

使用已有的狼模型和自制低多边形松林，演示同一个项目中手写 Python 与编辑器蓝图的协作。

## 玩法

- 第一次按 WASD 开始 60 秒游戏计时。按住 Shift 奔跑，Space 跳跃，鼠标转向。
- 靠近西坡、北岭、东坡的金色星晶即可拾取，顺序不限。小地图上方是北方，白色箭头表示玩家朝向，绿色圆点是长老。
- 收齐三枚后走到长老面前，面向长老按 E。超时或成功后都可以重开。
- Esc 暂停、保存、读取、重开或退出。G 切换位置、视角、脚本数和 UI FPS。UI FPS 只衡量页面刷新。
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
```

第一条使用模拟场景与可控时钟，验证拾取去重、提前交付、存读档、暂停、超时、胜利、重开及导出资源。
第二条要求图形环境和 Vulkan 驱动。它在 build 下创建项目副本，隔离存档，等待资源加载，注入 W 验证原生移动，
再用控制器恢复接口定位至各检查点，验证原生触发器、存读档、再次拾取和 E 键交付。成功输出 WolfDemo passed 后退出。
这条路线不验证实际键盘、鼠标、完整走位和画面质量。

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

- blueprints/quest.py 是手写玩法脚本。公开的标量变量保存拾取位图、剩余时间和计时状态。
- bp-demo-000001.json 负责狼的动画、长老区域事件和交互日志。相邻的同名 Python 文件由蓝图生成。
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
