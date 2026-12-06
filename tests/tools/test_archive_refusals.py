"""Archive refusals carry a code; archive outcomes stay data.

Every site raises ``BridgeError(code, message)`` where it detects the problem, so no caller
parses message text. A malformed archive is an outcome with diagnostics, not a refusal:
``parse_archive`` raises ``ArchiveParseError`` carrying its own code, and a missing resource
becomes a diagnostic instead of an exception.
"""
from pathlib import Path
import sys

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

from archive.assets import asset_operation  # noqa: E402
from archive.errors import ArchiveParseError  # noqa: E402
from archive.parser import parse_archive  # noqa: E402
from archive.project import create_project, project_info, update_metadata  # noqa: E402
from archive.writer import save_scene  # noqa: E402
from errors import BridgeError  # noqa: E402


@pytest.fixture
def project(tmp_path):
    created = create_project({"path": str(tmp_path / "world"), "name": "World"})
    return Path(created["path"])


def test_an_unknown_asset_operation_is_refused(project):
    with pytest.raises(BridgeError) as raised:
        asset_operation({"root": str(project), "op": "nope"})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_an_unknown_request_key_is_refused(project):
    with pytest.raises(BridgeError) as raised:
        asset_operation({"root": str(project), "op": "validate", "hash": True})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_a_missing_asset_is_a_value_not_a_refusal(project):
    assert asset_operation({
        "root": str(project), "op": "contains", "route": "Assets/Models/x.ply",
        "allow_missing": True,
    }) == {"found": False}


def test_project_info_on_a_missing_project_is_refused(project, tmp_path):
    with pytest.raises(BridgeError) as raised:
        project_info({"path": str(tmp_path / "missing")})

    assert raised.value.code == "INVALID_PROJECT_PATH"


def test_a_malformed_archive_carries_its_own_code(project):
    (project / "scene.ini").write_text("this is not an ini\n", encoding="utf-8")

    with pytest.raises(ArchiveParseError) as raised:
        parse_archive(str(project))

    assert raised.value.code


def test_a_save_of_a_foreign_scene_is_refused(project):
    with pytest.raises(ValueError):
        save_scene({"project_path": str(project), "scene": {
            "id": "other.ini", "actors": [], "cameras": [], "active_camera_id": "",
            "sun": {"direction": [0, 1, 0]}, "physics": {}}})


def test_a_malformed_save_request_is_refused(project):
    with pytest.raises((KeyError, TypeError)):
        save_scene({})


def test_update_metadata_consumes_settings_before_reading_the_project_info(tmp_path):
    # The panel posts `{path, settings}`; the function consumes `settings` and then reads the
    # stored metadata back through `project_info`, whose strict key check only accepts `path`.
    # A setting the archive no longer stores is dropped instead of being written back.
    created = create_project({"path": str(tmp_path / "world"), "name": "Before"})
    saved = update_metadata({"path": created["path"],
                             "settings": {"name": "After", "core_version": "2.0.0"}})

    assert saved["name"] == "After"
    assert "core_version" not in saved
    assert "core_version" not in (Path(created["path"]) / "scene.ini").read_text(encoding="utf-8")
