"""WolfDemo: a small playable showcase project and packaging fixture."""
import hashlib
import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEMO = ROOT / "tests/fixtures/wolf_demo"
sys.path.insert(0, str(ROOT / "embedded_python"))


def test_project_and_scene_are_consistent():
    project = json.loads((DEMO / "project.json").read_text(encoding="utf-8"))
    assert project["schema"] == "corona.project/1"
    scene_path = DEMO / "scenes/main.scene.json"
    scene = json.loads(scene_path.read_text(encoding="utf-8"))
    assert scene["id"] == project["startup_scene"]
    assert scene["simulation"] is True
    guids = {actor["actor_guid"] for actor in scene["actors"]}
    game = json.loads((DEMO / "game.json").read_text(encoding="utf-8"))
    assert game["player"] in guids
    assert all(trigger["actor"] in guids for trigger in game["triggers"])
    for actor in scene["actors"]:
        if actor["actor_guid"] in {game["player"], *[t["actor"] for t in game["triggers"]]}:
            assert actor.get("mechanics", {}).get("body_type")


def test_blueprint_module_matches_document_and_handlers():
    document = json.loads((DEMO / "blueprints/bp-demo-000001.json").read_text(encoding="utf-8"))
    module_path = DEMO / "blueprints" / document["python"]["file"]
    digest = hashlib.sha256(module_path.read_bytes()).hexdigest()
    assert digest == document["python"]["sha256"]

    spec = importlib.util.spec_from_file_location("wolf_demo_blueprint", module_path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    for kind in ("start", "asset_ready", "trigger_enter", "trigger_exit", "interact"):
        assert module.HANDLERS[kind], kind
