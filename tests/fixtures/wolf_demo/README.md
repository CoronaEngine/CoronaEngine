# WolfDemo

A small playable project used as an engine feature showcase and as the packaging smoke test.

## Controls

- `WASD` move, `Shift` run
- `Space` jump
- Mouse look
- `E` greet the elder wolf
- `Esc` pause / quit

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

```powershell
python build_tools/pack_game.py --project tests/fixtures/wolf_demo --out build/wolf_demo_package
```

Then run `build/wolf_demo_package/play.bat`.

## Test

```powershell
python -m pytest tests/tools/test_wolf_demo.py -q
```
