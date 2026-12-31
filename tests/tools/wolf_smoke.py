"""Run the WolfDemo route inside a native Player, without touching user saves."""
from pathlib import Path
import time


def route(ctx):
    # This function runs only inside a disposable copy of the game.
    import math
    from host import bootstrap

    game = bootstrap._game_runtime
    inputs = ctx.input
    inputs.live_enabled = False
    result = Path(__file__).with_name("result.txt")
    deadline = time.monotonic() + 45

    def until(condition, label):
        while not condition():
            if time.monotonic() > deadline:
                raise TimeoutError(label)
            yield 0.0

    def go(x, z):
        game.controller.restore(dict(x=x, y=0, z=z, yaw=0, pitch=-0.19))

    try:
        if Path(__file__).with_name("script-input.flag").exists():
            yield 0.0  # Let project configuration and startup handlers finish.
            mouse = ctx.input.mouse
            if game.controller is not None or mouse.mode != "absolute":
                raise RuntimeError("default controls remained active")
            inputs.start_recording()
            inputs.inject(dict(kind="keyDown", code="Escape", modifier_mask=3, timestamp_ns=123))
            yield 0.0
            if game.paused or not ctx.input.modifiers.ctrl or not ctx.input.events[-1]["modifiers"]["shift"]:
                raise RuntimeError("script input or shortcut override failed")
            inputs.inject(dict(kind="keyUp", code="Escape", modifier_mask=0))
            yield 0.0
            clip = result.with_name("input.json")
            inputs.stop_recording(clip)
            inputs.play(clip)
            yield 0.0
            if not inputs.keys.pressed("Escape") or inputs.events[-1]["source"] != "replay":
                raise RuntimeError("replay press missing")
            yield 0.0
            if not inputs.keys.released("Escape") or inputs.stats.replayed != 2:
                raise RuntimeError("replay release missing")
            yield 0.0
            if inputs.stats.capacity == 0:
                raise RuntimeError("missing input queue statistics")
            mouse.cursor = "crosshair"
            yield 0.1
            mouse.set_cursor_rgba(16, 16, bytes([20, 200, 180, 255]) * 256, 8, 8)
            yield 0.1
            mouse.cursor = "default"
            mouse.set_viewport(10, 20, 400, 200)
            inputs.inject(dict(kind="mouse", event="move", x=210, y=120))
            yield 0.0
            if mouse.normalized_position != (0.5, 0.5) or not mouse.inside_viewport:
                raise RuntimeError("viewport conversion failed")
            result.write_text("script-input", encoding="utf-8")
            return
        yield from until(lambda: game.controller is not None, "player")
        yield from until(lambda: all(a.asset_state == ctx.sdk.AssetState.Ready
                                     for a in ctx.scene.actors), "asset loading")
        # Feed relative motion before controller.update, then wait for Mechanics.
        controller = game.controller
        initial = controller.yaw
        for offset in (math.pi / 2, -math.pi / 2, 0):
            yaw = initial + offset
            dx = (yaw - controller.yaw) / controller.config["look_sensitivity"]
            inputs.inject(dict(kind="mouse", event="move", dx=dx, dy=0))
            yield 0.0
            if not math.isclose(controller.yaw, yaw, abs_tol=1e-5):
                raise RuntimeError("mouse motion did not turn the camera")
            yield from until(lambda: abs(math.remainder(controller.facing_yaw - yaw,
                                                       math.tau)) < 0.08, "camera facing")
        inputs.inject_many([dict(kind=kind, code="KeyM") for kind in ("keyDown", "keyUp")])
        yield 0.0
        if ctx.input.mouse.mode != "absolute" or game.hud.get("展开") != "1":
            raise RuntimeError("trail map did not open")
        yield 0.15
        inputs.inject(dict(kind="mouse", event="down", button="left",
                           viewport_width=1200, viewport_height=800,
                           x=600 - 6 * 592 / 26, y=400 + 4 * 592 / 26))
        inputs.inject(dict(kind="mouse", event="up", button="left"))
        yield 0.0
        if game.hud.get("追踪") != "0" or ctx.input.mouse.mode != "relative":
            raise RuntimeError("trail map selection failed")
        inputs.inject(dict(kind="keyDown", code="KeyW"))
        yield 0.0
        if not ctx.input.keys.pressed("KeyW"):
            raise RuntimeError("press missing from script input")
        yield from until(lambda: game.controller.state()["z"] > 0.25, "forward motion")
        if not ctx.input.keys.held("KeyW"):
            raise RuntimeError("key state lost between frames")
        inputs.inject(dict(kind="keyUp", code="KeyW"))
        yield 0.0
        if not ctx.input.keys.released("KeyW") or ctx.input.keys.held("KeyW"):
            raise RuntimeError("release missing from script input")
        for count, (x, z) in enumerate([(-6, 5), (0, 12), (6, 5)], 1):
            go(x, z)
            yield from until(lambda: game.hud["星晶"] == str(count), f"pickup {count}")
            if count == 1 and game.hud.get("追踪") != "-1":
                raise RuntimeError("collected marker still tracked")
            if count == 1 and not game.save()["saved"]:
                raise RuntimeError("save failed")
            if count == 2:
                if not game.load()["loaded"]:
                    raise RuntimeError("load failed")
                yield from until(lambda: game.hud["星晶"] == "1" and
                                 ctx.actor("g-shard-1").position.y == 0, "restore pickup")
                go(x, z)
                yield from until(lambda: game.hud["星晶"] == "2", "collect again")
        go(0, 16)
        yield from until(lambda: game.target and game.target["guid"] == "g-wolf-elder-0001",
                         "elder interaction")
        inputs.inject(dict(kind="keyDown", code="KeyE"))
        yield 0.0
        raise RuntimeError(f"expected victory, got {game.state}")
    except Exception as exc:
        result.write_text(f"{exc!r} {game.info()}", encoding="utf-8")
    finally:
        game.quit()


def check_victory(ctx, event):
    # Victory pauses ticks. This last script runs after the quest handler.
    from host import bootstrap
    game = bootstrap._game_runtime
    if event.get("target") == "g-wolf-elder-0001" and game.state == "won":
        Path(__file__).with_name("result.txt").write_text("won", encoding="utf-8")
        game.quit()


HANDLERS = {"start": [route], "interact": [check_victory]}


def main():
    import argparse
    import os
    import shutil
    import subprocess
    import tempfile

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path, help="Path to the Player executable")
    parser.add_argument("--project", type=Path,
                        default=Path(__file__).resolve().parents[1] / "fixtures/wolf_demo")
    parser.add_argument("--script-input", action="store_true",
                        help="Exercise script-owned input with the sample controller disabled")
    args = parser.parse_args()
    exe = args.engine.resolve(strict=True)
    scratch = Path(__file__).resolve().parents[2] / "build"
    scratch.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="wolf-smoke-", dir=scratch) as tmp:
        project = Path(tmp) / "game"
        shutil.copytree(args.project, project)
        script = project / "blueprints/zz_smoke.py"
        shutil.copyfile(__file__, script)
        if args.script_input:
            (project / "game.json").write_text('{"input":{"defaults":false}}', encoding="utf-8")
            script.with_name("script-input.flag").touch()
        env = dict(os.environ, CORONA_GAME_USER_DIR=str(Path(tmp) / "user"))
        subprocess.run([str(exe), "--game", str(project)], cwd=exe.parent,
                       env=env, check=True, timeout=100)
        result = script.with_name("result.txt").read_text(encoding="utf-8")
        if args.script_input and result == "script-input":
            print("WolfDemo passed: injection, replay, stats, modifiers, cursors, viewport")
            return
        if args.script_input or result != "won":
            raise SystemExit(result)
        print("WolfDemo passed: camera facing, map, tracking, move, pickups, save, load, elder, victory")


if __name__ == "__main__":
    main()
