"""Project directories are allocated by the archive layer, not by its callers.

The editor used to pick creative_world_1, _2, ... by looping over the filesystem before asking
Python to create the project - while Python creates its own directories anyway. This pins the
behaviour that replaced it: sequential names, occupied slots skipped, and the display name
following the directory index so the two cannot disagree.
"""
import configparser
from pathlib import Path
import sys

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

from archive.project import create_project_in  # noqa: E402
from errors import BridgeError  # noqa: E402


def _request(base: Path, stem: str = "creative_world") -> dict:
    return {"base_dir": str(base), "dir_stem": stem, "display_base": "创造世界"}


def test_a_retired_world_key_is_refused(tmp_path):
    # `[world]` and `[multiplayer]` are gone from the format; a caller still sending them is
    # refused instead of having them silently written into scene.ini.
    with pytest.raises(BridgeError) as raised:
        create_project_in({"base_dir": str(tmp_path), "dir_stem": "multiplayer_host",
                           "display_base": "联机房主", "multiplayer": {"role": "host"}})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_directories_are_sequential_and_the_name_follows(tmp_path):
    first = create_project_in(_request(tmp_path))
    second = create_project_in(_request(tmp_path))

    assert Path(first["path"]).name == "creative_world_1"
    assert Path(second["path"]).name == "creative_world_2"
    assert first["name"] == "创造世界_1"
    assert second["name"] == "创造世界_2"


def test_the_project_is_actually_written(tmp_path):
    created = create_project_in(_request(tmp_path))
    scene = Path(created["path"]) / "scene.ini"
    assert scene.is_file()
    config = configparser.ConfigParser(interpolation=None)
    config.read(scene, encoding="utf-8")
    assert set(config.sections()) == {"format", "scene", "environment", "actors"}
    assert Path(created["project_path"]) == Path(created["path"])
    assert Path(created["base_dir"]) == tmp_path


def test_an_occupied_slot_is_skipped(tmp_path):
    (tmp_path / "creative_world_1").mkdir()
    (tmp_path / "creative_world_2").mkdir()

    created = create_project_in(_request(tmp_path))
    assert Path(created["path"]).name == "creative_world_3"
