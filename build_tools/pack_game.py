#!/usr/bin/env python3
"""Pack a project into a runnable game folder.

The package is the existing engine host plus a game payload: the engine exe and its runtime
DLLs, ``CabbageEditor`` (Python runtime + the game page), and the project itself. Debug
artifacts (PDBs, ILKs, editor sources, logs) are left out. No C++ changes and no second
executable: the launcher sets ``CORONA_GAME_PROJECT`` and starts the host.
"""
from __future__ import annotations

import argparse
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_ENGINE = ROOT / "build/conan/examples/relwithdebinfo/examples/engine/RelWithDebInfo"
DEFAULT_PAGE = ROOT / "tests/fixtures/game_page/index.html"
DEFAULT_OUT = ROOT / "build/game"

SKIP_DIRS = {
    "CoronaProjects", "logs", "__pycache__", "tests", "node_modules",
    "src", "dev", "test-results", "playwright-report",
}
SKIP_FILES = ("*.pdb", "*.ilk", "*.exp", "*.lib", "diag_*.txt", "debug.log")
SKIP_EDITOR_FILES = (
    "README.md", "API_OWNERSHIP.md", "ARCHITECTURE.md", "requirements.txt",
    "runtime-requirements.txt", ".env.example", ".gitignore",
)


def sync_python(engine: Path) -> None:
    source = ROOT / "embedded_python"
    target = engine / "CabbageEditor"
    for path in source.rglob("*"):
        relative = path.relative_to(source)
        if any(part in {"tests", "__pycache__"} for part in relative.parts):
            continue
        destination = target / relative
        if path.is_dir():
            destination.mkdir(parents=True, exist_ok=True)
        else:
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, destination)


def ignore_for(engine: Path):
    engine = engine.resolve()

    def ignore(directory: str, names: list[str]) -> set[str]:
        current = Path(directory).resolve()
        ignored = set()
        for name in names:
            if name in SKIP_DIRS:
                ignored.add(name)
                continue
            if any(Path(name).match(pattern) for pattern in SKIP_FILES):
                ignored.add(name)
                continue
            if current == engine / "CabbageEditor":
                if name == "Frontend":
                    ignored.add(name)  # replaced with the single game page
                elif name in SKIP_EDITOR_FILES:
                    ignored.add(name)
        return ignored

    return ignore


def write_launcher(out: Path) -> None:
    (out / "play.bat").write_text(
        "@echo off\r\n"
        "cd /d \"%~dp0\"\r\n"
        "set CORONA_GAME_PROJECT=project\r\n"
        "start \"\" corona_engine.exe\r\n",
        encoding="utf-8",
    )
    (out / "README.txt").write_text(
        "CoronaEngine game package\r\n"
        "\r\n"
        "双击 play.bat 启动游戏。\r\n"
        "工程在 project\\ 下；改蓝图请用编辑器打开它（编辑器不在本包内）。\r\n"
        "按键说明见游戏画面左下角；ESC 退出。\r\n"
        "日志会写到 logs\\。\r\n",
        encoding="utf-8",
    )


def directory_size(path: Path) -> int:
    total = 0
    for item in path.rglob("*"):
        if item.is_file():
            total += item.stat().st_size
    return total


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, help="v2 project directory")
    parser.add_argument("--engine", default=str(DEFAULT_ENGINE), help="deployed engine directory")
    parser.add_argument("--out", default=None, help="output package directory")
    parser.add_argument("--page", default=str(DEFAULT_PAGE), help="game page html")
    parser.add_argument("--no-sync", action="store_true", help="skip syncing embedded_python")
    args = parser.parse_args()

    engine = Path(args.engine).resolve()
    project = Path(args.project).resolve()
    page = Path(args.page).resolve()
    exe = engine / "corona_engine.exe"
    if not exe.is_file():
        raise SystemExit(f"engine not found: {exe}")
    if not (project / "project.json").is_file():
        raise SystemExit(f"not a project: {project}")
    if not page.is_file():
        raise SystemExit(f"page not found: {page}")

    if not args.no_sync:
        sync_python(engine)

    out = Path(args.out).resolve() if args.out else DEFAULT_OUT / project.name
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    print(f"copying engine runtime from {engine}")
    shutil.copytree(engine, out, ignore=ignore_for(engine), dirs_exist_ok=True)

    frontend = out / "CabbageEditor" / "Frontend"
    if frontend.exists():
        shutil.rmtree(frontend)
    dist = frontend / "dist"
    dist.mkdir(parents=True)
    shutil.copy2(page, dist / "index.html")

    shutil.copytree(project, out / "project")
    write_launcher(out)

    size = directory_size(out)
    print(f"package: {out}")
    print(f"size:   {size / (1024 * 1024):.0f} MB")
    print(f"start:  {out / 'play.bat'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
