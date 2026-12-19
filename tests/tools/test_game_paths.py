"""User-owned game data paths must be stable, writable and outside the package."""
import json
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import game_paths  # noqa: E402


def write_project(root: Path, project_id: str) -> None:
    root.mkdir(parents=True)
    (root / "project.json").write_text(
        json.dumps({"schema": "corona.project/1", "id": project_id, "name": "Demo"}),
        encoding="utf-8")


def test_game_data_uses_project_id_and_does_not_create_directories(tmp_path):
    project = tmp_path / "renamed-folder"
    write_project(project, "stable-project-id")
    data = game_paths.game_user_data_dir(
        project, environ={"LOCALAPPDATA": str(tmp_path / "local"),
                          "HOME": str(tmp_path / "home")})
    base = tmp_path / "local" if os.name == "nt" else tmp_path / "home" / ".local" / "share"
    assert data == base / "CoronaEngine" / "Games" / "stable-project-id"
    assert not data.exists()


def test_game_data_override_wins(tmp_path):
    project = tmp_path / "game"
    write_project(project, "id")
    override = tmp_path / "portable-data"
    data = game_paths.game_user_data_dir(
        project, environ={"CORONA_GAME_USER_DIR": str(override)})
    assert data == override


def test_unsafe_project_id_is_filtered(tmp_path):
    project = tmp_path / "game"
    write_project(project, "../bad/id:")
    data = game_paths.game_user_data_dir(
        project, environ={"LOCALAPPDATA": str(tmp_path / "local"),
                          "HOME": str(tmp_path / "home")})
    assert data.name == "bad_id"
    assert data.parent.name == "Games"
