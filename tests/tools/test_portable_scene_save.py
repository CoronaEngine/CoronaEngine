"""A save writes back what the parser produced: an actor row and a camera row survive it."""
import copy
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

from archive.parser import parse_archive
from archive.writer import save_scene

HEADER = "[format]\ntype=corona_scene_folder\nversion=1\n"
ACTORS = (
    "[actors]\n"
    "box.name=Box\n"
    "box.actor_guid=g1\n"
    "box.route=\n"
    "box.geometry.position=1, 2, 3\n"
    "box.geometry.rotation=0, 0, 0\n"
    "box.geometry.scale=1, 1, 1\n"
    "box.visible=false\n"
    'box.material.overrides=[{"name":"*","metallic":0.5}]\n'
    "box.mechanics.body_type=static\n"
)
CAMERA = "[camera]\ncount=1\ncamera0.id=main\ncamera0.position=0, 1, -5\ncamera0.fov=60\n"


def _project(tmp_path, text):
    root = tmp_path / "world"
    (root / "Assets").mkdir(parents=True)
    (root / "assets.manifest.json").write_text(
        '{"format":"corona_scene_assets","version":1,"bundles":[]}', encoding="utf-8")
    (root / "scene.ini").write_text(text, encoding="utf-8")
    return root


def _save(root, scene):
    # The live state adapts the two fields whose name differs between parser and writer.
    for actor in scene["actors"]:
        actor["geometry"] = actor["transform"]
        actor["body_type"] = actor["mechanics"].get("body_type")
    return save_scene({"project_path": str(root), "scene": {
        "id": scene["route"], "active_camera_id": scene["active_camera_id"],
        "cameras": scene["cameras"], "actors": scene["actors"],
        "sun": {"direction": scene["environment"]["sun_direction"]},
        "physics": scene["environment"]["physics"],
    }})


def test_an_actor_row_survives_a_save(tmp_path):
    root = _project(tmp_path, HEADER + ACTORS)
    before = parse_archive(str(root))["scene"]
    expected = copy.deepcopy(before["actors"])

    _save(root, before)

    after = parse_archive(str(root))["scene"]
    assert after["actors"] == expected
    assert after["actors"][0]["material"]["overrides"] == [{"name": "*", "metallic": 0.5}]
    assert after["actors"][0]["mechanics"] == {"body_type": "static"}
    assert after["actors"][0]["visible"] is False
    assert after["actors"][0]["transform"]["position"] == [1.0, 2.0, 3.0]


def test_a_camera_row_survives_a_save(tmp_path):
    root = _project(tmp_path, HEADER + CAMERA)
    before = parse_archive(str(root))["scene"]

    _save(root, before)

    after = parse_archive(str(root))["scene"]
    assert after["cameras"] == before["cameras"]
    assert after["active_camera_id"] == "main"
