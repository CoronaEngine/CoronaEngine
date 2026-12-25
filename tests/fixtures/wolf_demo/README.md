# WolfDemo

A small playable project used as an engine feature showcase and as the packaging smoke test.

## Controls

- `WASD` move, `Shift` run
- `Space` jump
- Mouse look
- `E` greet the elder wolf
- `Esc` pause / quit

The HUD page lives at `ui/index.html` and belongs to the project; `run_game.py`
and the exported package both read it directly.

## What it exercises

- Engine swept movement (`Actor::move`): floor grounding, collision, jump
- Follow camera and mouse look
- Engine trigger volume: approaching the elder shows the HUD prompt
- Engine asset/animation events: both wolves play the idle clip after load
- Blueprint actions: `set_hud`, `broadcast`, `log`, `win`
- Interaction: `on_interact` completes the objective

## Run

```powershell
python build_tools/run_game.py --project tests/fixtures/wolf_demo
```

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

## Test

```powershell
python -m pytest tests/embedded_python/test_wolf_demo.py -q
```
