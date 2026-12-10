#!/usr/bin/env python3
"""Run a project as a game on the existing engine host (manual test harness).

This is not the final packer: it syncs ``embedded_python`` into the deployed
``CabbageEditor``, swaps the frontend page for the game page, launches
``corona_engine.exe`` with ``CORONA_GAME_PROJECT`` and restores the editor page on exit.
The engine and the C++ side are untouched.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_ENGINE = ROOT / "build/conan/examples/relwithdebinfo/examples/engine/RelWithDebInfo"
DEFAULT_PAGE = ROOT / "tests/fixtures/game_page/index.html"
SKIP_DIRS = {"tests", "__pycache__"}


def sync_python(engine: Path) -> None:
    source = ROOT / "embedded_python"
    target = engine / "CabbageEditor"
    for path in source.rglob("*"):
        relative = path.relative_to(source)
        if any(part in SKIP_DIRS for part in relative.parts):
            continue
        destination = target / relative
        if path.is_dir():
            destination.mkdir(parents=True, exist_ok=True)
        else:
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, destination)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, help="v2 project directory")
    parser.add_argument("--engine", default=str(DEFAULT_ENGINE), help="deployed engine directory")
    parser.add_argument("--page", default=str(DEFAULT_PAGE), help="game page html")
    parser.add_argument("--no-sync", action="store_true", help="skip syncing embedded_python")
    args = parser.parse_args()

    engine = Path(args.engine).resolve()
    exe = engine / "corona_engine.exe"
    page = Path(args.page).resolve()
    project = Path(args.project).resolve()
    if not exe.is_file():
        raise SystemExit(f"engine not found: {exe}")
    if not page.is_file():
        raise SystemExit(f"page not found: {page}")
    if not (project / "project.json").is_file():
        raise SystemExit(f"not a project: {project}")

    if not args.no_sync:
        sync_python(engine)

    dist = engine / "CabbageEditor" / "Frontend" / "dist"
    index = dist / "index.html"
    backup = dist / "index.editor-backup.html"
    if not index.is_file():
        raise SystemExit(f"deployed editor page missing: {index}")
    if not backup.exists():
        shutil.copy2(index, backup)

    environment = os.environ.copy()
    environment["CORONA_GAME_PROJECT"] = str(project)
    print(f"game:   {project}")
    print(f"engine: {exe}")
    print(f"page:   {page}")
    print("ESC 退出；引擎日志在 engine/logs/")
    try:
        shutil.copy2(page, index)
        return subprocess.call(
            [str(exe)], cwd=str(engine), env=environment,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    finally:
        if backup.exists():
            shutil.copy2(backup, index)
            backup.unlink()
        print("editor page restored")


if __name__ == "__main__":
    raise SystemExit(main())
