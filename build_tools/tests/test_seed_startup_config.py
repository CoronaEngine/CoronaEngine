"""Default startup-config seeding preserves local configuration and plugin lists."""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "seed_startup_config.py"


def _seed(source: Path, destination: Path, *plugins: str) -> subprocess.CompletedProcess[str]:
    command = [sys.executable, str(SCRIPT), "--source", str(source), "--destination", str(destination)]
    for plugin in plugins:
        command.extend(["--plugin", plugin])
    return subprocess.run(command, capture_output=True, text=True)


def _write(path: Path, data: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data), encoding="utf-8")


def test_missing_destination_copies_source_and_adds_plugins(tmp_path: Path):
    source = tmp_path / "default.json"
    _write(source, {"profiling": {"switch_profile": False}})
    destination = tmp_path / "runtime" / "CoronaEngine.json"

    result = _seed(source, destination, "name=python,path=plugins/python/corona_python_plugin")

    assert result.returncode == 0, result.stderr
    data = json.loads(destination.read_text(encoding="utf-8"))
    assert data["profiling"]["switch_profile"] is False
    assert data["plugins"] == [
        {
            "name": "python",
            "path": "plugins/python/corona_python_plugin",
            "enabled": True,
            "options": {},
        }
    ]


def test_existing_destination_without_plugins_gets_plugin_list(tmp_path: Path):
    source = tmp_path / "default.json"
    _write(source, {"profiling": {"switch_profile": False}})
    destination = tmp_path / "CoronaEngine.json"
    _write(destination, {"profiling": {"switch_profile": True}})

    result = _seed(source, destination, "name=python,path=plugins/python/corona_python_plugin")

    assert result.returncode == 0, result.stderr
    data = json.loads(destination.read_text(encoding="utf-8"))
    assert data["profiling"]["switch_profile"] is True
    assert [entry["name"] for entry in data["plugins"]] == ["python"]


def test_existing_destination_with_plugins_is_not_overwritten(tmp_path: Path):
    source = tmp_path / "default.json"
    _write(source, {"profiling": {"switch_profile": False}})
    destination = tmp_path / "CoronaEngine.json"
    original = {"profiling": {"switch_profile": True}, "plugins": [{"name": "custom", "path": "custom"}]}
    _write(destination, original)
    before = destination.read_bytes()

    result = _seed(source, destination, "name=python,path=plugins/python/corona_python_plugin")

    assert result.returncode == 0, result.stderr
    assert destination.read_bytes() == before


def test_no_plugin_args_keeps_copy_if_absent_behavior(tmp_path: Path):
    source = tmp_path / "default.json"
    source.write_text('{"profiling":{"switch_profile":false}}\n', encoding="utf-8")
    destination = tmp_path / "CoronaEngine.json"

    result = _seed(source, destination)

    assert result.returncode == 0, result.stderr
    assert destination.read_bytes() == source.read_bytes()


def test_utf8_bom_destination_is_accepted(tmp_path: Path):
    source = tmp_path / "default.json"
    _write(source, {"profiling": {"switch_profile": False}})
    destination = tmp_path / "CoronaEngine.json"
    destination.write_text(
        '\ufeff{"profiling":{"switch_profile":true}}', encoding="utf-8"
    )

    result = _seed(source, destination, "name=python,path=plugins/python/corona_python_plugin")

    assert result.returncode == 0, result.stderr
    data = json.loads(destination.read_text(encoding="utf-8-sig"))
    assert [entry["name"] for entry in data["plugins"]] == ["python"]


def test_invalid_source_is_reported(tmp_path: Path):
    source = tmp_path / "default.json"
    source.write_text("not json", encoding="utf-8")
    destination = tmp_path / "CoronaEngine.json"

    result = _seed(source, destination)

    assert result.returncode != 0
    assert not destination.exists()


def test_cef_and_python_defaults_can_be_enabled_independently(tmp_path: Path):
    source, destination = tmp_path / "defaults.json", tmp_path / "CoronaEngine.json"
    _write(source, {})
    cef = "name=cef,path=plugins/cef/corona_cef_plugin"
    python = "name=python,path=plugins/python/corona_python_plugin"
    assert _seed(source, destination, cef, python).returncode == 0
    data = json.loads(destination.read_text(encoding="utf-8"))
    assert [item["name"] for item in data["plugins"]] == ["cef", "python"]
    data["plugins"][0]["enabled"] = False
    _write(destination, data)
    assert _seed(source, destination, cef, python).returncode == 0
    assert json.loads(destination.read_text(encoding="utf-8")) == data


def test_cmake_seeds_built_plugins(tmp_path: Path):
    seed = SCRIPT.parents[1] / "cmake/corona_seed_startup_config.cmake"
    source = tmp_path / "defaults.json"
    _write(source, {})
    for plugins in (["cef"], ["python"], ["cef", "python"]):
        destination = tmp_path / f"config-{'-'.join(plugins)}.json"
        args = ["cmake", f"-DSTARTUP_CONFIG_SOURCE={source}",
                f"-DSTARTUP_CONFIG_DESTINATION={destination}", f"-DPYTHON_EXECUTABLE={sys.executable}"]
        args.append("-DPLUGIN_ARGS=" + ";".join(
            f"name={name},path=plugins/{name}/corona_{name}_plugin" for name in plugins))
        subprocess.run([*args, "-P", str(seed)], check=True)
        result = json.loads(destination.read_text(encoding="utf-8"))
        assert [item["name"] for item in result["plugins"] if item["enabled"]] == plugins


def test_plugin_manifest_defaults_and_local_overrides(tmp_path: Path):
    source, dest = tmp_path / "default.json", tmp_path / "CoronaEngine.json"
    manifest = tmp_path / "plugins/telemetry/plugin.json"
    _write(source, {})
    startup = {"required": False, "dependencies": ["clock", {"name": "storage", "version": ">=2.0"}], "options": {"period": 3}}
    _write(manifest, {"name": "telemetry", "target": "telemetry_module", "startup": startup})
    command = [sys.executable, str(SCRIPT), "--source", str(source), "--destination", str(dest),
               "--manifest", str(manifest), "telemetry_bin"]
    subprocess.run(command, check=True)
    assert json.loads(dest.read_text(encoding="utf-8")) == {"plugins": [
        {"name": "telemetry", "enabled": True, "path": "plugins/telemetry/telemetry_bin", **startup}
    ]}
    _write(dest, {"plugins": []})
    subprocess.run(command, check=True)
    assert json.loads(dest.read_text(encoding="utf-8")) == {"plugins": []}
    for invalid in ({"path": "outside"}, {"required": 1}, {"dependencies": "clock"},
                    {"dependencies": [{"name": "clock", "version": ">=2."}]},
                    {"dependencies": ["clock", {"name": "clock", "version": "1"}]}):
        _write(manifest, {"name": "telemetry", "startup": invalid})
        assert subprocess.run(command, capture_output=True).returncode != 0


def test_packages_include_only_selected_plugin_trees(tmp_path: Path):
    tools = SCRIPT.parents[1]
    output = tmp_path / "build"
    for relative in ("corona_engine.exe", "plugins/cef/corona_cef_plugin.dll",
                     "libcef.dll", "icudtl.dat", "plugins/cef/libcef.dll",
                     "plugins/cef/locales/fr.pak", "plugins/cef/locales/zh-CN.pak",
                     "CabbageEditor/Frontend/dist/index.html", "CabbageEditor/main.py",
                     "CabbageEditor/Frontend/node_modules.old/unwanted.js",
                     "plugins/clock/media/tick.wav", "plugins/clock/logs/test.txt",
                     "plugins/clock/clock.dll", "plugins/clock/config/clock.ini",
                     "plugins/python/corona_python_plugin.dll"):
        path = output / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    for product, manifest in (("editor", "manifest.json"), ("player", "runtime-manifest.json")):
        dest = tmp_path / product
        key = f"CORONA_{product.upper()}"
        install = tmp_path / f"{product}.cmake"
        install.write_text(
            f'cmake_minimum_required(VERSION 3.24)\ninclude("{tools.as_posix()}/cmake/corona_{product}_install.cmake")\n',
            encoding="utf-8")
        subprocess.run([
            "cmake", f"-DCORONA_BUILD_TOOLS_DIR={tools.as_posix()}",
            f"-D{key}_BUILD_OUTPUT={output.as_posix()}", f"-D{key}_EXECUTABLE=corona_engine.exe",
            f"-D{key}_TEMPLATE_DIR={tools.as_posix()}/packaging/{product}",
            f"-DCMAKE_INSTALL_PREFIX={dest.as_posix()}", "-DCORONA_ENABLE_CEF=ON",
            "-DCORONA_ENABLE_PYTHON=OFF", "-DCORONA_PLUGIN_NAMES=cef;clock", "-P", str(install),
        ], check=True)
        files = json.loads((dest / manifest).read_text(encoding="utf-8"))["files"]
        assert "plugins/cef/corona_cef_plugin.dll" in {item["path"] for item in files}
        assert (dest / "plugins/cef/corona_cef_plugin.dll").is_file()
        assert not (dest / "plugins/python").exists()
        assert (dest / "plugins/clock/clock.dll").is_file()
        assert (dest / "plugins/clock/config/clock.ini").is_file()
        assert (dest / "plugins/clock/media/tick.wav").is_file()
        assert not (dest / "plugins/clock/logs/test.txt").exists()
        assert (dest / "plugins/cef/libcef.dll").is_file()
        assert (dest / "plugins/cef/locales/zh-CN.pak").is_file()
        assert (dest / "plugins/cef/locales/fr.pak").exists() == (product == "player")
        assert (dest / "CabbageEditor/Frontend/dist/index.html").exists() == (product == "editor")
        assert not (dest / "CabbageEditor/Frontend/node_modules.old").exists()
        assert not (dest / "CabbageEditor/main.py").exists()
        if sys.platform == "win32":
            assert not (dest / "libcef.dll").exists()
            assert not (dest / "icudtl.dat").exists()


def test_legacy_default_migration_is_narrow_and_idempotent(tmp_path):
    from build_tools.scripts.seed_startup_config import seed, manifest_default

    root = SCRIPT.parents[2] / "plugins"
    manifests = [(root / name / "plugin.json", f"corona_{name}_plugin") for name in ("cef", "python")]
    cef, python = [manifest_default(*m) for m in manifests]
    src, dest = tmp_path / "defaults.json", tmp_path / "CoronaEngine.json"
    _write(src, {})
    for original in ([], [dict(python, enabled=False)], [dict(python, options={"test": 1})],
                     [dict(python, path="custom")], [python, dict(cef, enabled=False)],
                     [python, {"name": "clock", "path": "clock"}]):
        _write(dest, {"plugins": original})
        before = dest.read_bytes()
        seed(src, dest, [], manifests)
        assert dest.read_bytes() == before

    _write(dest, {"plugins": [python], "display": {"width": 800}})
    seed(src, dest, [], manifests[1:])
    assert json.loads(dest.read_text())["plugins"] == [python]
    seed(src, dest, [], manifests)
    assert json.loads(dest.read_text()) == {"plugins": [cef, python], "display": {"width": 800}}
    before = dest.read_bytes()
    seed(src, dest, [], manifests)
    assert dest.read_bytes() == before
