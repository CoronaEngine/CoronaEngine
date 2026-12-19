#!/usr/bin/env python3
"""Run a project as a game on the existing engine host (manual test harness).

The engine host reads ``<project>/ui/index.html`` directly in game mode, so this
script neither syncs Python files nor replaces the editor page in the deployed
engine directory. Use ``export_game.py`` to build a distributable package.
"""
from __future__ import annotations

import argparse
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_ENGINE = ROOT / "build/examples/relwithdebinfo/src/RelWithDebInfo"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, help="v2 project directory")
    parser.add_argument("--engine", default=str(DEFAULT_ENGINE), help="deployed engine directory")
    args = parser.parse_args()

    engine = Path(args.engine).resolve()
    exe = engine / "corona_engine.exe"
    project = Path(args.project).resolve()
    page = project / "ui" / "index.html"
    if not exe.is_file():
        raise SystemExit(f"engine not found: {exe}")
    if not page.is_file():
        raise SystemExit(f"game page not found: {page}")
    if not (project / "project.json").is_file():
        raise SystemExit(f"not a project: {project}")

    print(f"game:   {project}")
    print(f"engine: {exe}")
    print(f"page:   {page}")
    print("ESC 退出；存档与日志在用户数据目录")
    return subprocess.call(
        [str(exe), "--game", str(project)], cwd=str(engine),
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


if __name__ == "__main__":
    raise SystemExit(main())
