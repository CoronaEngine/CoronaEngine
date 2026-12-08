"""The parsed-to-SDK and live-to-archive conversions, without an engine."""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

from archive import live  # noqa: E402
from archive.parser import parse_archive  # noqa: E402
from archive.project import create_project  # noqa: E402
from archive.writer import save_scene  # noqa: E402

HEADER = "[format]\ntype=corona_scene_folder\nversion=1\n"
SCENE = (
    "[scene]\nname = World\n"
    "[environment]\nsun_direction=0, 1, 0\ngravity=0, -9.8, 0\nfloor_y=0.0\n"
    "[camera]\ncount=2\nactive_id=second\n"
    "camera0.id=main\ncamera0.position=0, 1, -5\ncamera0.fov=60\n"
    "camera1.id=second\ncamera1.position=3, 2, -8\ncamera1.fov=35\n"
    "[actors]\n"
    "box.name=Box\nbox.actor_guid=g1\nbox.route=\n"
    "box.geometry.position=1, 2, 3\nbox.geometry.rotation=0.1, 0.2, 0.3\nbox.geometry.scale=2, 2, 2\n"
    "box.visible=false\n"
    'box.material.overrides=[{"name":"*","metallic":0.5}]\n'
    "box.mechanics.body_type=kinematic\n"
)


def _project(tmp_path):
    root = tmp_path / "world"
    (root / "Assets").mkdir(parents=True)
    (root / "assets.manifest.json").write_text(
        '{"format":"corona_scene_assets","version":1,"bundles":[]}', encoding="utf-8")
    (root / "scene.ini").write_text(HEADER + SCENE, encoding="utf-8")
    return root


def _identity_reads(parsed):
    """Feed the parsed values back as if the engine reported exactly them."""
    scene = parsed["scene"]
    cameras = [
        {"id": index + 1, "active": camera["id"] == scene["active_camera_id"],
         "pose": {key: camera[key] for key in ("position", "forward", "world_up", "fov")},
         "view": dict(camera.get("view") or {}),
         "projection": dict(camera.get("projection") or {}),
         "vision": dict(camera.get("vision") or {})}
        for index, camera in enumerate(scene["cameras"])
    ]
    mapping = [{"id": camera["id"], "camera": index + 1}
               for index, camera in enumerate(scene["cameras"])]
    active = next(entry["camera"] for entry in mapping if entry["id"] == scene["active_camera_id"])
    environment = dict(scene["environment"])

    def mechanics_of(actor):
        authored = actor.get("mechanics") or {}
        if not authored:
            return {}
        result = {"body": authored.get("body_type", "dynamic")}
        for key in ("mass", "restitution", "damping"):
            if key in authored:
                result[key] = authored[key]
        for key in ("lock_linear", "lock_angular"):
            if key in authored:
                result[key] = authored[key]
        return result

    return {
        "environment": environment,
        "active_camera": active,
        "scene": {"name": scene["name"], "enabled": scene.get("enabled", True),
                  "simulation": scene.get("simulation", False)},
        "cameras": cameras,
        "actors": [
            {
                "id": index + 1,
                "guid": actor["actor_guid"],
                "name": actor["name"],
                "visible": actor["visible"],
                "has_body": bool(actor.get("mechanics")),
                "mechanics": mechanics_of(actor),
                "materials": actor["material"]["overrides"],
                "transform": {
                    "position": actor["transform"]["position"],
                    "rotation": dict(zip(("pitch", "yaw", "roll"), actor["transform"]["rotation"])),
                    "scale": actor["transform"]["scale"],
                },
            }
            for index, actor in enumerate(scene["actors"])
        ],
    }, mapping


def test_actor_desc_maps_the_authored_fields(tmp_path):
    root = _project(tmp_path)
    actor = parse_archive(str(root))["scene"]["actors"][0]

    desc = live.actor_desc(actor, str(root))

    assert desc["guid"] == "g1"
    assert desc["name"] == "Box"
    assert desc["visible"] is False
    assert desc["transform"]["rotation"] == {"pitch": 0.1, "yaw": 0.2, "roll": 0.3}
    assert desc["transform"]["scale"] == [2.0, 2.0, 2.0]
    assert desc["materials"] == [{"name": "*", "metallic": 0.5}]
    assert "geometry" not in desc          # an empty route imports nothing
    assert desc["mechanics"] == {"body": "kinematic"}


def test_actor_desc_carries_the_import_scale(tmp_path):
    actor = {
        "name": "Scaled", "actor_guid": "scaled", "route": str(tmp_path / "mesh.obj"),
        "import_scale": 0.5,
        "transform": {"position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1]},
        "visible": True, "mechanics": {}, "material": {"overrides": []},
    }

    desc = live.actor_desc(actor, str(tmp_path))

    assert desc["geometry"] == {"model": str(tmp_path / "mesh.obj"), "scale": 0.5}


def test_actor_desc_keeps_an_external_route_absolute(tmp_path):
    actor = {
        "name": "Surface", "actor_guid": "external-1", "route": str(tmp_path / "mesh.obj"),
        "transform": {"position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1]},
        "visible": True,
        "material": {"principled": {"base_color": [0.2, 0.4, 0.6], "roughness": 0.25,
                                    "transmission": {"kind": "sqrt", "a": 0.5}}},
        "mechanics": {"body_type": "phantom"},
    }

    desc = live.actor_desc(actor, "/nowhere")

    assert desc["geometry"] == {"model": str(tmp_path / "mesh.obj")}
    assert desc["mechanics"] == {"body": "phantom"}
    # The textured transmission expression has no SDK slot; the scalar fields still map.
    assert desc["materials"] == [{"name": "*", "base_color": [0.2, 0.4, 0.6, 1.0], "roughness": 0.25}]


def test_camera_and_environment_descriptions(tmp_path):
    root = _project(tmp_path)
    scene = parse_archive(str(root))["scene"]

    camera = live.camera_desc(scene["cameras"][1])
    environment = live.environment_desc(scene)

    assert camera["pose"]["position"] == [3.0, 2.0, -8.0]
    assert camera["pose"]["fov"] == 35.0
    assert environment["sun_direction"] == [0.0, 1.0, 0.0]
    assert environment["gravity"] == [0.0, -9.8, 0.0]
    assert environment["floor_y"] == 0.0


def test_save_state_round_trips_through_the_writer(tmp_path):
    root = _project(tmp_path)
    before = parse_archive(str(root))["scene"]
    reads, mapping = _identity_reads(parse_archive(str(root)))

    state = live.save_state(parse_archive(str(root)), reads, mapping)
    save_scene({"project_path": str(root), "scene": state})

    after = parse_archive(str(root))["scene"]
    assert after["actors"] == before["actors"]
    assert after["cameras"] == before["cameras"]
    assert after["active_camera_id"] == "second"
    for key, value in before["environment"].items():
        assert after["environment"][key] == value


def test_save_state_drops_an_actor_the_live_scene_no_longer_has(tmp_path):
    root = _project(tmp_path)
    parsed = parse_archive(str(root))
    reads, mapping = _identity_reads(parsed)
    reads["actors"] = []

    state = live.save_state(parsed, reads, mapping)

    assert state["actors"] == []
    assert json.dumps(state["cameras"])  # cameras still carry their rows


FULL = (
    "[scene]\nname=Full\nenabled=false\nsimulation=true\n"
    "[environment]\nsun_direction=0, 1, 0\nsun_intensity=42\nsky_intensity=84\n"
    "gravity=0, -4, 0\nfloor_y=-1\nfloor_restitution=0.25\nfixed_dt=0.02\n"
    "[camera]\ncount=1\nactive_id=cam\n"
    "camera0.id=cam\ncamera0.position=1, 2, 3\ncamera0.fov=50\n"
    "camera0.view_open=true\ncamera0.view_width=800\ncamera0.view_height=600\n"
    "camera0.near_plane=0.2\ncamera0.far_plane=500\ncamera0.projection_mirrored=true\n"
    "camera0.vision_render_mode=restir\ncamera0.vision_denoiser=relax\ncamera0.vision_denoise=true\n"
    "[actors]\n"
    "a.name=FullActor\na.actor_guid=gfull\na.route=\n"
    "a.geometry.position=1, 2, 3\na.geometry.rotation=0, 0, 0\na.geometry.scale=1, 1, 1\n"
    "a.geometry.import_flags=3\na.geometry.import_scale=0.5\n"
    "a.visible=true\n"
    "a.mechanics.body_type=kinematic\na.mechanics.mass=3\na.mechanics.restitution=0.2\n"
    "a.mechanics.damping=0.5\n"
    "a.mechanics.lock_linear=[true,false,true]\na.mechanics.lock_angular=[false,true,false]\n"
)


def _full_project(tmp_path):
    root = tmp_path / "full"
    (root / "Assets").mkdir(parents=True)
    (root / "Assets" / "mesh.obj").write_text("o mesh\n", encoding="utf-8")
    (root / "assets.manifest.json").write_text(
        '{"format":"corona_scene_assets","version":1,"bundles":[]}', encoding="utf-8")
    (root / "scene.ini").write_text(HEADER + FULL, encoding="utf-8")
    return root


def test_old_sun_and_physics_sections_are_removed(tmp_path):
    root = tmp_path / "legacy"
    (root / "Assets").mkdir(parents=True)
    (root / "assets.manifest.json").write_text(
        '{"format":"corona_scene_assets","version":1,"bundles":[]}', encoding="utf-8")
    (root / "scene.ini").write_text(
        HEADER + "[sun]\nsun_direction=0, 1, 0\n"
        "[physics]\ngravity=0, -9.8, 0\nfloor_y=0.0\n", encoding="utf-8")
    parsed = parse_archive(str(root))
    assert parsed["scene"]["environment"] == {}

    reads, mapping = _identity_reads(parsed)
    state = live.save_state(parsed, reads, mapping)
    save_scene({"project_path": str(root), "scene": state})
    text = (root / "scene.ini").read_text(encoding="utf-8")
    assert "[sun]" not in text
    assert "[physics]" not in text
    assert "[environment]" in text
    after = parse_archive(str(root))["scene"]["environment"]
    assert after["sun_direction"] == [1.0, 1.0, 1.0]
    assert after["gravity"] == [0.0, -9.8, 0.0]


def test_full_sdk_state_round_trips(tmp_path):
    root = _full_project(tmp_path)
    parsed = parse_archive(str(root))
    scene = parsed["scene"]
    actor = scene["actors"][0]
    camera = scene["cameras"][0]

    assert scene["enabled"] is False and scene["simulation"] is True
    assert scene["environment"]["sun_intensity"] == 42.0
    assert scene["environment"]["sky_intensity"] == 84.0
    assert actor["import_flags"] == 3
    assert actor["import_scale"] == 0.5
    assert actor["mechanics"] == {
        "body_type": "kinematic", "mass": 3.0, "restitution": 0.2, "damping": 0.5,
        "lock_linear": [True, False, True], "lock_angular": [False, True, False],
    }
    assert camera["view"] == {"open": True, "width": 800, "height": 600}
    assert camera["projection"] == {"near_plane": 0.2, "far_plane": 500.0, "mirrored": True}
    assert camera["vision"] == {"render_mode": "restir", "denoiser": "relax", "denoise": True}

    actor_desc = live.actor_desc(actor, str(root))
    assert actor_desc["mechanics"] == {
        "body": "kinematic", "mass": 3.0, "restitution": 0.2, "damping": 0.5,
        "lock_linear": [True, False, True], "lock_angular": [False, True, False],
    }
    assert live.camera_desc(camera)["view"]["width"] == 800
    assert live.camera_vision(camera)["denoiser"] == "relax"
    assert live.environment_desc(scene)["sun_intensity"] == 42.0
    reads, mapping = _identity_reads(parsed)
    state = live.save_state(parsed, reads, mapping)
    save_scene({"project_path": str(root), "scene": state})
    after = parse_archive(str(root))["scene"]
    assert after["actors"] == scene["actors"]
    assert after["cameras"] == scene["cameras"]
    assert after["enabled"] is False and after["simulation"] is True
    assert after["environment"]["sun_intensity"] == 42.0
    assert after["environment"]["fixed_dt"] == 0.02
