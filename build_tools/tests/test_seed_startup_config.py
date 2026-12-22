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
