import json
import sys
import zipfile
from pathlib import Path

import pytest

from build_tools import export_game


def make_project(root: Path, *, with_ui: bool = True) -> Path:
    sys.path.insert(0, str(export_game.EMBEDDED_PYTHON))
    from archive.project_v2 import write_project

    project = root / "project"
    project.mkdir(parents=True)
    write_project(project, "Demo")
    (project / "game.json").write_text(
        json.dumps({"player": "g-player", "camera": 0}), encoding="utf-8")
    (project / "blueprints").mkdir()
    (project / "blueprints" / "bp.py").write_text("VALUE = 1\n", encoding="utf-8")
    (project / "README.md").write_text("not shipped", encoding="utf-8")
    (project / ".git").mkdir()
    (project / ".git" / "config").write_text("not shipped", encoding="utf-8")
    if with_ui:
        (project / "ui").mkdir()
        (project / "ui" / "index.html").write_text("<html>game</html>", encoding="utf-8")
    return project


def make_runtime(root: Path, version: str = "0.5.0") -> Path:
    runtime = root / "runtime"
    for relative in (
        "corona_engine.exe",
        "CabbageEditor/main.py",
        "CabbageEditor/game_runtime.py",
        "CabbageEditor/host/bootstrap.py",
        "plugins/python/corona_python_plugin.dll",
        "plugins/python/python-runtime/Lib/site.py",
        "web/index.html",
    ):
        path = runtime / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f"stub {relative}", encoding="utf-8")
    (runtime / "README-运行说明.txt").write_text("runtime readme", encoding="utf-8")
    (runtime / "runtime-manifest.json").write_text(json.dumps({
        "schema": export_game.RUNTIME_SCHEMA,
        "product": export_game.RUNTIME_PRODUCT,
        "version": version,
        "revision": "abc12345",
        "platform": "windows-x64",
        "configuration": "Release",
        "files": [],
    }), encoding="utf-8")
    return runtime


def snapshot(directory: Path) -> dict[str, bytes]:
    return {path.relative_to(directory).as_posix(): path.read_bytes()
            for path in sorted(directory.rglob("*")) if path.is_file()}


def test_export_composes_runtime_and_project_without_mutating_inputs(tmp_path):
    project = make_project(tmp_path)
    runtime = make_runtime(tmp_path)
    before_runtime = snapshot(runtime)
    before_project = snapshot(project)
    out = tmp_path / "dist" / "Demo-2.1.0-win64"

    summary = export_game.export_game(
        project, runtime, out, version="2.1.0", make_zip=True)

    assert summary["version"] == "2.1.0"
    assert (out / "corona_engine.exe").read_bytes() == b"stub corona_engine.exe"
    assert (out / "plugins" / "python" / "corona_python_plugin.dll").is_file()
    assert not (out / "python-runtime").exists()
    assert (out / "game" / "project.json").is_file()
    assert (out / "game" / "ui" / "index.html").is_file()
    assert (out / "game" / "blueprints" / "bp.py").is_file()
    assert not (out / "game" / "README.md").exists()
    assert not (out / "game" / ".git").exists()
    assert not (out / "README-运行说明.txt").exists()
    assert (out / "启动游戏.cmd").is_file()
    launcher = (out / "启动游戏.cmd").read_text(encoding="utf-8")
    assert "corona_engine.exe" in launcher and "--game \"game\"" in launcher

    manifest = json.loads((out / "game.manifest.json").read_text(encoding="utf-8"))
    assert manifest["schema"] == export_game.GAME_SCHEMA
    assert manifest["game"]["name"] == "Demo"
    assert manifest["game"]["version"] == "2.1.0"
    assert manifest["engine"]["version"] == "0.5.0"
    assert manifest["ui"] == "game/ui/index.html"
    assert [entry["path"] for entry in manifest["project"]["files"]] == [
        "assets/index.json", "blueprints/bp.py", "game.json", "project.json",
        "scenes/main.scene.json", "ui/index.html",
    ]

    archive = tmp_path / "dist" / "Demo-2.1.0-win64.zip"
    assert summary["archive"] == str(archive)
    with zipfile.ZipFile(archive) as bundle:
        names = set(bundle.namelist())
    assert "Demo-2.1.0-win64/game.manifest.json" in names
    assert "Demo-2.1.0-win64/game/project.json" in names
    assert "Demo-2.1.0-win64/game/README.md" not in names

    assert snapshot(runtime) == before_runtime
    assert snapshot(project) == before_project


def test_export_accepts_a_runtime_zip(tmp_path):
    runtime = make_runtime(tmp_path)
    archive = tmp_path / "runtime.zip"
    with zipfile.ZipFile(archive, "w") as output:
        for path in runtime.rglob("*"):
            if path.is_file():
                output.write(path, path.relative_to(runtime).as_posix())
    out = tmp_path / "package"
    export_game.export_game(make_project(tmp_path), archive, out)
    assert (out / "game.manifest.json").is_file()


def test_export_refuses_existing_output_and_keeps_it(tmp_path):
    runtime = make_runtime(tmp_path)
    project = make_project(tmp_path)
    out = tmp_path / "package"
    out.mkdir()
    (out / "keep.txt").write_text("keep", encoding="utf-8")
    with pytest.raises(export_game.ExportError, match="输出位置已存在"):
        export_game.export_game(project, runtime, out)
    assert (out / "keep.txt").read_text(encoding="utf-8") == "keep"


def test_export_requires_ui_entry_when_ui_directory_exists(tmp_path):
    runtime = make_runtime(tmp_path)
    project = make_project(tmp_path, with_ui=False)
    (project / "ui").mkdir()
    with pytest.raises(export_game.ExportError, match="ui/index.html"):
        export_game.export_game(project, runtime, tmp_path / "package")


def test_export_rejects_incomplete_runtime(tmp_path):
    runtime = make_runtime(tmp_path)
    (runtime / "web" / "index.html").unlink()
    with pytest.raises(export_game.ExportError, match="web/index.html"):
        export_game.export_game(make_project(tmp_path), runtime, tmp_path / "package")
