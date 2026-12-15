"""Default animation survives archive save/load and live state mirroring."""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

from archive import live  # noqa: E402
from archive.parser import parse_archive  # noqa: E402
from archive.project import create_project  # noqa: E402
from archive.writer import save_scene  # noqa: E402


def test_actor_animation_survives_scene_save_and_parse(tmp_path):
    created = create_project({"path": str(tmp_path / "world"), "name": "World"})
    root = Path(created["path"])
    manifest = json.loads((root / "project.json").read_text(encoding="utf-8"))
    entry = manifest["scenes"][0]
    path = root / entry["path"]
    scene = json.loads(path.read_text(encoding="utf-8"))
    scene["actors"] = [{
        "actor_guid": "g1", "name": "Wolf", "route": "",
        "import_flags": 0, "import_scale": 1.0,
        "geometry": {"position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1]},
        "visible": True, "material": {"overrides": []},
        "animation": {"clip": "Idle", "loop": False, "speed": 1.5},
    }]
    save_scene({"project_path": str(root), "scene": scene})

    parsed = parse_archive(str(root))
    actor = parsed["scene"]["actors"][0]
    assert actor["animation"] == {"clip": "Idle", "loop": False, "speed": 1.5}


def test_live_save_state_preserves_the_default_animation():
    parsed = {
        "scene": {
            "route": "scenes/main.scene.json", "name": "Main",
            "actors": [{
                "actor_guid": "g1", "name": "Wolf", "route": "",
                "animation": {"clip": "Idle", "loop": False, "speed": 1.5},
            }],
            "cameras": [], "environment": {}, "active_camera_id": "",
        }
    }
    reads = {
        "actors": [{"guid": "g1", "name": "Wolf", "route": "",
                    "transform": {"position": [0, 0, 0]}, "visible": True,
                    "materials": [], "has_body": False}],
        "cameras": [], "environment": {}, "scene": {}, "active_camera": 0,
    }
    state = live.save_state(parsed, reads)
    assert state["actors"][0]["animation"] == {"clip": "Idle", "loop": False, "speed": 1.5}
