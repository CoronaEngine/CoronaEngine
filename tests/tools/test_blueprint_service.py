"""The blueprint service turns editor signals into project files.

The project service is faked at the state level: ``_project`` is the only thing the
blueprint service reads, so the fixture installs one instead of building a scene.
"""
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

import blueprint_service  # noqa: E402
import project_service  # noqa: E402
from archive.project import create_project  # noqa: E402
from errors import BridgeError  # noqa: E402


@pytest.fixture
def project(tmp_path, monkeypatch):
    root = tmp_path / "proj"
    create_project({"path": str(root), "name": "Blueprint"})
    monkeypatch.setattr(project_service, "_project", {
        "root": root, "scene": 1, "cameras": [], "active": None,
        "parsed": {"scene": {"id": "scene-1"}},
    })
    return root


def test_list_is_empty_before_any_blueprint_exists(project):
    assert blueprint_service.list_documents(1) == {"scene_id": "scene-1", "documents": []}


def test_get_unknown_id_is_refused(project):
    with pytest.raises(BridgeError) as error:
        blueprint_service.get_document(1, "bp-abc-123456")
    assert error.value.code == "BLUEPRINT_NOT_FOUND"


def test_ids_outside_the_pattern_are_refused(project):
    with pytest.raises(BridgeError) as error:
        blueprint_service.get_document(1, "../../project.json")
    assert error.value.code == "INVALID_ARGUMENT"


def test_scene_key_follows_the_open_project(project):
    assert project_service.scene_key(1) == "scene-1"
    assert project_service.scene_key(2) is None
