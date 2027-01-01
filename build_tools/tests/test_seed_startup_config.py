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
    startup = {"required": False, "dependencies": ["clock"], "options": {"period": 3}}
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
    for invalid in ({"path": "outside"}, {"required": 1}, {"dependencies": "clock"}):
        _write(manifest, {"name": "telemetry", "startup": invalid})
        assert subprocess.run(command, capture_output=True).returncode != 0
