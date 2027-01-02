import json
import os
import stat
import sys
import zipfile
from pathlib import Path

import pytest

from build_tools import export_game


def make_project(root: Path, *, with_ui: bool = True) -> Path:
    export_game._ensure_embedded_python()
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


def make_runtime(
    root: Path,
    version: str = "0.5.0",
    *,
    platform_name: str | None = None,
) -> Path:
    platform_name = platform_name or export_game.host_platform()
    runtime = root / "runtime"
    executable = export_game.runtime_executable(platform_name)
    if platform_name.startswith("windows-"):
        plugin = "corona_python_plugin.dll"
        site = "plugins/python/python-runtime/Lib/site.py"
    else:
        plugin = "corona_python_plugin.so"
        site = "plugins/python/python-runtime/lib/python3.13/site.py"
    for relative in (
        executable,
        "CabbageEditor/main.py",
        "CabbageEditor/game_runtime.py",
        "CabbageEditor/host/bootstrap.py",
        "CabbageEditor/host/ui_rpc.py",
        "CabbageEditor/blueprint_codegen.py",
        "CabbageEditor/blueprint_catalog.py",
        "CabbageEditor/interface_registry.py",
        f"plugins/python/{plugin}",
        site,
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
        "platform": platform_name,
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
    platform_name = export_game.host_platform()
    executable = export_game.runtime_executable(platform_name)
    windows = platform_name.startswith("windows-")
    out = tmp_path / "dist" / f"Demo-2.1.0-{platform_name}"

    summary = export_game.export_game(
        project, runtime, out, version="2.1.0", make_zip=True)

    assert summary["version"] == "2.1.0"
    assert (out / executable).read_bytes() == f"stub {executable}".encode()
    plugin = "corona_python_plugin.dll" if windows else "corona_python_plugin.so"
    assert (out / "plugins" / "python" / plugin).is_file()
    assert not (out / "python-runtime").exists()
    assert (out / "game" / "project.json").is_file()
    assert (out / "game" / "ui" / "index.html").is_file()
    assert (out / "game" / "blueprints" / "bp.py").is_file()
    assert not (out / "game" / "README.md").exists()
    assert not (out / "game" / ".git").exists()
    assert not (out / "README-运行说明.txt").exists()
    launcher_name = "启动游戏.cmd" if windows else "启动游戏.sh"
    assert (out / launcher_name).is_file()
    launcher = (out / launcher_name).read_text(encoding="utf-8")
    assert executable in launcher
    assert "--game" in launcher and "game" in launcher
    if not windows:
        assert (out / "启动游戏.cmd").exists() is False
        if os.name != "nt":
            assert (out / launcher_name).stat().st_mode & stat.S_IXUSR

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

    archive = tmp_path / "dist" / f"Demo-2.1.0-{platform_name}.zip"
    assert summary["archive"] == str(archive)
    with zipfile.ZipFile(archive) as bundle:
        names = set(bundle.namelist())
    assert f"{out.name}/game.manifest.json" in names
    assert f"{out.name}/game/project.json" in names
    assert f"{out.name}/game/README.md" not in names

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


def test_export_upgrades_only_unmodified_generated_ui(tmp_path):
    source = make_project(tmp_path)
    page = source / "ui/index.html"
    old = page.read_bytes()
    document = {
        "format": "corona.ui/1",
        "resolution": {"width": 1280, "height": 720},
        "screens": [{"id": "hud", "name": "HUD", "visibleWhen": "always", "widgets": []}],
        "generated": {"file": "index.html", "sha256": export_game._sha256(page)},
    }
    (source / "ui/ui.json").write_text(json.dumps(document), encoding="utf-8")
    destination = tmp_path / "game"
    entries = export_game._copy_project(source, destination)
    output = destination / "ui/index.html"
    assert "__rpcEndpoint" in output.read_text(encoding="utf-8")
    digest = export_game._sha256(output)
    assert next(e for e in entries if e["path"] == "ui/index.html")["sha256"] == digest
    assert json.loads((destination / "ui/ui.json").read_text())["generated"]["sha256"] == digest
    assert page.read_bytes() == old

    page.write_bytes(b"custom game")
    export_game._copy_project(source, tmp_path / "custom")
    assert (tmp_path / "custom/ui/index.html").read_bytes() == b"custom game"


def test_runtime_requires_ui_rpc(tmp_path):
    runtime = make_runtime(tmp_path)
    (runtime / "CabbageEditor/host/ui_rpc.py").unlink()
    with pytest.raises(export_game.ExportError, match="ui_rpc"):
        export_game.validate_runtime(runtime)


def test_export_scripts_follow_the_local_plugin_manifest(tmp_path, monkeypatch):
    monkeypatch.setattr(export_game, "ROOT", tmp_path)
    plugin = tmp_path / "plugins/custom"
    scripts = plugin / "tools"
    scripts.mkdir(parents=True)
    manifest = plugin / "plugin.json"
    manifest.write_text(json.dumps({"export_scripts": "tools",
                                    "player": {"project": export_game.PROJECT_SCHEMA}}))
    assert export_game._project_scripts() == scripts
    manifest.write_text(json.dumps({"export_scripts": "../custom/tools",
                                    "player": {"project": export_game.PROJECT_SCHEMA}}))
    with pytest.raises(export_game.ExportError):
        export_game._project_scripts()


def test_packaged_game_can_import_without_editor_tree(tmp_path):
    import shutil
    import subprocess

    source = export_game._project_scripts()
    assert source == Path(__file__).resolve().parents[2] / "plugins/python/scripts"
    manifest = source.parent / "player-files.txt"
    for entry in manifest.read_text(encoding="utf-8").splitlines():
        if not entry or entry.startswith("#"):
            continue
        paths = (source / entry).rglob("*.py") if entry.endswith("/") else [source / entry]
        for path in paths:
            target = tmp_path / path.relative_to(source)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target)
    player = json.loads((source.parent / "plugin.json").read_text(encoding="utf-8"))["player"]
    for required in player["required_files"]:
        assert (tmp_path / Path(required).relative_to("CabbageEditor")).is_file()
    for excluded in ("editor", "ui", "mcp_server", "blueprint/service.py", "host/mcp.py", "tests"):
        assert not (tmp_path / excluded).exists()
    check = """
import sys
sys.path.insert(0, sys.argv[1])
from game.runtime import GameRuntime
from host import ui_rpc
from blueprint import runtime
# Existing generated scripts use this public module name.
import blueprint_runtime
assert blueprint_runtime.BlueprintRuntime is runtime.BlueprintRuntime
assert blueprint_runtime.vector_value is runtime.vector_value
assert blueprint_runtime.clip_value is runtime.clip_value
# Restart closes a live project without ever loading editor lease services.
from types import SimpleNamespace
from shared import project_service
closed = []
project_service._project = {"world": SimpleNamespace(destroy=lambda: closed.append(True))}
project_service.close_project()
assert closed == [True] and project_service._project is None
assert "editor" not in sys.modules
"""
    subprocess.run([sys.executable, "-I", "-B", "-c", check, str(tmp_path)], check=True)


def test_publish_tolerates_windows_lock_after_large_copy(tmp_path, monkeypatch):
    staging = tmp_path / "staged"
    staging.mkdir()
    target = tmp_path / "final"
    replace = export_game.os.replace
    delays = []

    def locked(source, destination):
        if sum(delays) < 12:
            raise PermissionError("still busy")
        replace(source, destination)

    monkeypatch.setattr(export_game.os, "replace", locked)
    monkeypatch.setattr(export_game.time, "sleep", delays.append)
    export_game._replace_with_retry(staging, target)
    assert target.is_dir() and not staging.exists()


def test_export_linux_layout_and_platform_validation(tmp_path, monkeypatch):
    monkeypatch.setattr(export_game, "host_platform", lambda: "linux-x64")
    runtime = make_runtime(tmp_path, platform_name="linux-x64")
    engine = runtime / "corona_engine"
    if os.name != "nt":
        engine.chmod(0o755)

    runtime_zip = tmp_path / "Player-linux-x64.zip"
    with zipfile.ZipFile(runtime_zip, "w") as output:
        for path in runtime.rglob("*"):
            if path.is_file():
                output.write(path, path.relative_to(runtime).as_posix())

    out = tmp_path / "WolfDemo-linux-x64"
    summary = export_game.export_game(
        make_project(tmp_path), runtime_zip, out, make_zip=True)
    assert summary["archive"] == str(tmp_path / "WolfDemo-linux-x64.zip")
    assert (out / "corona_engine").is_file()
    assert (out / "启动游戏.sh").is_file()
    assert not (out / "启动游戏.cmd").exists()
    launcher = (out / "启动游戏.sh").read_text(encoding="utf-8")
    assert "exec \"$DIR/corona_engine\" --game \"$DIR/game\"" in launcher
    if os.name != "nt":
        assert (out / "corona_engine").stat().st_mode & stat.S_IXUSR
        assert (out / "启动游戏.sh").stat().st_mode & stat.S_IXUSR
    manifest = json.loads((out / "game.manifest.json").read_text(encoding="utf-8"))
    assert manifest["engine"]["platform"] == "linux-x64"
    with zipfile.ZipFile(summary["archive"]) as bundle:
        assert "WolfDemo-linux-x64/corona_engine" in bundle.namelist()
        assert "WolfDemo-linux-x64/启动游戏.sh" in bundle.namelist()

    windows_runtime = make_runtime(
        tmp_path / "windows", platform_name="windows-x64")
    with pytest.raises(export_game.ExportError, match="不支持的运行时平台"):
        export_game.export_game(
            tmp_path / "project", windows_runtime, tmp_path / "rejected")


def test_export_macos_uses_app_bundle_executable_and_command_launcher(tmp_path, monkeypatch):
    monkeypatch.setattr(export_game, "host_platform", lambda: "macos-arm64")
    runtime = make_runtime(tmp_path, platform_name="macos-arm64")
    executable = "corona_engine.app/Contents/MacOS/corona_engine"
    assert export_game.runtime_executable("macos-arm64") == executable
    assert executable in export_game.runtime_required("macos-arm64")

    out = tmp_path / "WolfDemo-macos-arm64"
    summary = export_game.export_game(
        make_project(tmp_path), runtime, out, make_zip=True)
    assert (out / executable).read_bytes() == f"stub {executable}".encode()
    launcher = out / "启动游戏.command"
    assert launcher.is_file()
    content = launcher.read_text(encoding="utf-8")
    assert f'exec "$DIR/{executable}" --game "$DIR/game" "$@"' in content
    assert not (out / "启动游戏.sh").exists()
    assert not (out / "启动游戏.cmd").exists()
    if os.name != "nt":
        assert (out / executable).stat().st_mode & stat.S_IXUSR
        assert launcher.stat().st_mode & stat.S_IXUSR
    manifest = json.loads((out / "game.manifest.json").read_text(encoding="utf-8"))
    assert manifest["engine"]["platform"] == "macos-arm64"
    with zipfile.ZipFile(summary["archive"]) as bundle:
        assert f"WolfDemo-macos-arm64/{executable}" in bundle.namelist()
        assert "WolfDemo-macos-arm64/启动游戏.command" in bundle.namelist()


@pytest.mark.skipif(os.name == "nt", reason="POSIX symlinks are not generally available on Windows")
def test_prepare_runtime_restores_relative_symlinks_from_zip(tmp_path):
    archive = tmp_path / "runtime.zip"
    with zipfile.ZipFile(archive, "w") as output:
        output.writestr("target.txt", "payload")
        link = zipfile.ZipInfo("app/link.txt")
        link.create_system = 3  # Unix mode bits are meaningful.
        link.external_attr = (stat.S_IFLNK | 0o777) << 16
        output.writestr(link, "../target.txt")

    runtime, cleanup = export_game._prepare_runtime(archive, tmp_path)
    try:
        restored = runtime / "app" / "link.txt"
        assert restored.is_symlink()
        assert os.readlink(restored) == "../target.txt"
        assert restored.read_text(encoding="utf-8") == "payload"
    finally:
        if cleanup is not None:
            cleanup.cleanup()


def test_runtime_uses_packaged_plugin_declarations(tmp_path):
    root = make_runtime(tmp_path)
    manifest = root / "runtime-manifest.json"
    data = json.loads(manifest.read_text())
    data["plugins"] = []
    manifest.write_text(json.dumps(data))
    with pytest.raises(export_game.ExportError, match="corona.project"):
        export_game.validate_runtime(root)
    # A new provider can supply the project format with different filenames.
    (root / "CabbageEditor/main.py").unlink()
    module = root / "plugins/custom/runner.dll"
    module.parent.mkdir()
    module.touch()
    player = {"project": export_game.PROJECT_SCHEMA, "required_files": ["plugins/custom/config.ini"]}
    data["plugins"] = [{"name": "custom", "module": "plugins/custom/runner.dll", "player": player}]
    manifest.write_text(json.dumps(data))
    with pytest.raises(export_game.ExportError, match="config.ini"):
        export_game.validate_runtime(root)
    (module.parent / "config.ini").touch()
    (root / "CoronaEngine.json").write_text(json.dumps({
        "plugins": [{"name": "custom", "path": "plugins/custom/runner.dll"}]}))
    assert export_game.validate_runtime(root)["plugins"] == data["plugins"]
    module.unlink()
    with pytest.raises(export_game.ExportError, match="runner.dll"):
        export_game.validate_runtime(root)
    for invalid in ("../outside", "/file", "C:/outside", 0):
        player["required_files"] = [invalid]
        manifest.write_text(json.dumps(data))
        with pytest.raises(export_game.ExportError, match="路径"):
            export_game.validate_runtime(root)


def test_runtime_checks_effective_plugin_config_before_export(tmp_path):
    root = make_runtime(tmp_path)
    project = make_project(tmp_path)
    manifest = root / "runtime-manifest.json"
    data = json.loads(manifest.read_text())
    module = next((root / "plugins/python").glob("corona_python_plugin.*"))
    script = {"name": "python", "path": module.relative_to(root).with_suffix("").as_posix()}
    data["plugins"] = [{"name": "python", "module": module.relative_to(root).as_posix(),
                        "player": {"project": export_game.PROJECT_SCHEMA}}]
    config = root / "CoronaEngine.json"
    manifest.write_text(json.dumps(data))
    with pytest.raises(export_game.ExportError, match="CoronaEngine.json"):
        export_game.validate_runtime(root)
    for invalid in ({"plugin": []}, {"display": {"width": 0}},
                    {"profiling": {"switch_profile": "false"}}):
        config.write_text(json.dumps({"plugins": [script], **invalid}))
        with pytest.raises(export_game.ExportError, match="CoronaEngine.json"):
            export_game.validate_runtime(root)
    for entries in ([], [dict(script, enabled=False)], [dict(script, dependencies=["missing"])],
                    [dict(script, dependencies=["python"])], [dict(script, path="wrong")],
                    [dict(script, enabled="false")], [script, script],
                    [script, {"name": "missing", "path": "absent"}]):
        config.write_text(json.dumps({"plugins": entries}))
        with pytest.raises(export_game.ExportError, match="CoronaEngine.json"):
            export_game.export_game(project, root, tmp_path / "bad", version="1.0", make_zip=False)
        assert not (tmp_path / "bad").exists()

    # Missing optional branches must not invalidate an independent provider.
    config.write_text(json.dumps({"plugins": [script, {"name": "extra", "path": "absent",
                                                        "required": False}]}))
    assert export_game.validate_runtime(root) == data
    for name in ("clock", "base"):
        path = root / f"plugins/{name}/{name}{module.suffix}"
        path.parent.mkdir()
        path.touch()
        data["plugins"].append({"name": name, "module": path.relative_to(root).as_posix()})
    manifest.write_text(json.dumps(data))
    entries = [dict(script, dependencies=["clock"]),
               {"name": "clock", "path": "plugins/clock/clock", "dependencies": ["base"]},
               {"name": "base", "path": "plugins/base/base"}]
    config.write_text(json.dumps({"plugins": entries}))
    assert export_game.validate_runtime(root) == data
    entries[0]["dependencies"] = [{"name": "clock", "version": ">=1.10.2"}]
    config.write_text(json.dumps({"plugins": entries}))
    assert export_game.validate_runtime(root) == data
    for bad in ("", "1..0", ">=2.", "1.2.3.4", "1.x", "4294967296", "9" * 5000):
        entries[0]["dependencies"][0]["version"] = bad
        config.write_text(json.dumps({"plugins": entries}))
        with pytest.raises(export_game.ExportError):
            export_game.validate_runtime(root)
    entries[0]["dependencies"][0]["version"] = ">=1"
    entries[-1]["enabled"] = False
    config.write_text(json.dumps({"plugins": entries}))
    with pytest.raises(export_game.ExportError, match="base"):
        export_game.validate_runtime(root)
