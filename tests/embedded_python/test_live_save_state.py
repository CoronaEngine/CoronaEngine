import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

from archive import live  # noqa: E402


def test_save_state_keeps_the_live_route_for_new_actors():
    parsed = {
        "scene": {
            "route": "scenes/main.scene.json",
            "name": "Main",
            "actors": [],
            "cameras": [],
            "environment": {},
            "active_camera_id": "",
        }
    }
    reads = {
        "actors": [{
            "guid": "new-1",
            "name": "Palm_01.obj",
            "model_path": "C:/models/palm/Palm_01.obj",
            "transform": {"position": [0, 0, 0]},
            "visible": True,
            "materials": [],
            "has_body": False,
        }],
        "cameras": [],
        "environment": {},
        "scene": {},
        "active_camera": 0,
    }
    state = live.save_state(parsed, reads)
    assert state["actors"][0]["route"] == "C:/models/palm/Palm_01.obj"
