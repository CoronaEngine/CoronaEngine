"""Run the WolfDemo route inside a native Player, without touching user saves."""
from pathlib import Path
import time


def route(ctx):
    # This function runs only inside a disposable copy of the game.
    from host import bootstrap

    game = bootstrap._game_runtime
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
        yield from until(lambda: game.controller is not None, "player")
        yield from until(lambda: all(a.asset_state == ctx.sdk.AssetState.Ready
                                     for a in ctx.scene.actors), "asset loading")
        game.apply_event(dict(kind="keyDown", code="KeyW"))
        if not ctx.input.keys.pressed("KeyW"):
            raise RuntimeError("press missing from script input")
        yield from until(lambda: game.controller.state()["z"] > 0.25, "forward motion")
        if not ctx.input.keys.held("KeyW"):
            raise RuntimeError("key state lost between frames")
        game.apply_event(dict(kind="keyUp", code="KeyW"))
        if not ctx.input.keys.released("KeyW") or ctx.input.keys.held("KeyW"):
            raise RuntimeError("release missing from script input")
        for count, (x, z) in enumerate([(-6, 5), (0, 12), (6, 5)], 1):
            go(x, z)
            yield from until(lambda: game.hud["星晶"] == str(count), f"pickup {count}")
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
        game.apply_event(dict(kind="keyDown", code="KeyE"))
        if game.state != "won":
            raise RuntimeError(f"expected victory, got {game.state}")
        result.write_text("won", encoding="utf-8")
    except Exception as exc:
        result.write_text(f"{exc!r} {game.info()}", encoding="utf-8")
    finally:
        game.quit()


HANDLERS = {"start": [route]}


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
    args = parser.parse_args()
    exe = args.engine.resolve(strict=True)
    scratch = Path(__file__).resolve().parents[2] / "build"
    scratch.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="wolf-smoke-", dir=scratch) as tmp:
        project = Path(tmp) / "game"
        shutil.copytree(args.project, project)
        script = project / "blueprints/zz_smoke.py"
        shutil.copyfile(__file__, script)
        env = dict(os.environ, CORONA_GAME_USER_DIR=str(Path(tmp) / "user"))
        subprocess.run([str(exe), "--game", str(project)], cwd=exe.parent,
                       env=env, check=True, timeout=100)
        result = script.with_name("result.txt").read_text(encoding="utf-8")
        if result != "won":
            raise SystemExit(result)
        print("WolfDemo passed: move, pickups, save, load, elder, victory")


if __name__ == "__main__":
    main()
