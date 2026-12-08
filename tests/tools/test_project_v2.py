"""Versioned project archives: project.json + JSON scenes + indexed assets."""
from pathlib import Path
import json
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

from archive.assets import asset_operation  # noqa: E402
from archive.parser import parse_archive  # noqa: E402
from archive.project import create_project, project_info, update_metadata  # noqa: E402
from archive.writer import save_scene  # noqa: E402


def _create(tmp_path):
    created = create_project({"path": str(tmp_path / "world"), "name": "World"})
    return Path(created["path"])


def test_a_new_project_has_project_scene_and_asset_index(tmp_path):
    root = _create(tmp_path)

    assert (root / "project.json").is_file()
    assert (root / "scenes" / "main.scene.json").is_file()
    assert (root / "assets" / "index.json").is_file()
    assert not (root / "scene.ini").exists()

    project = json.loads((root / "project.json").read_text(encoding="utf-8"))
    scene = json.loads((root / "scenes" / "main.scene.json").read_text(encoding="utf-8"))
    index = json.loads((root / "assets" / "index.json").read_text(encoding="utf-8"))

    assert project["schema"] == "corona.project/1"
    assert project["startup_scene"] == scene["id"]
    assert project["scenes"][0]["path"] == "scenes/main.scene.json"
    assert scene["schema"] == "corona.scene/1"
    assert scene["environment"]["gravity"] == [0.0, -9.8, 0.0]
    assert index == {"format": "corona_scene_assets", "version": 1, "bundles": []}


def test_project_metadata_reads_and_renames_project_json(tmp_path):
    root = _create(tmp_path)

    assert project_info({"path": str(root)})["name"] == "World"
    assert update_metadata({"path": str(root), "settings": {"name": "Renamed"}})["name"] == "Renamed"
    assert json.loads((root / "project.json").read_text(encoding="utf-8"))["name"] == "Renamed"


def test_an_actor_can_reference_a_content_addressed_asset(tmp_path):
    root = _create(tmp_path)
    source = root / "wolf.obj"
    source.write_text("v 0 0 0\n", encoding="utf-8")
    imported = asset_operation({
        "root": str(root), "op": "import", "category": "Models", "source": str(source),
        "files": [{"relative": "wolf.obj", "source": str(source)}],
    })
    bundle = imported["bundle"]
    assert bundle["main"].startswith("assets/objects/Models/")

    manifest = json.loads((root / "project.json").read_text(encoding="utf-8"))
    scene_id = manifest["scenes"][0]["path"]
    state = {
        "id": scene_id, "name": "Main", "enabled": True, "simulation": False,
        "environment": {"sun_direction": [0.0, 1.0, 0.0]},
        "actors": [{
            "actor_guid": "wolf-guid", "name": "Wolf", "route": bundle["main"],
            "import_flags": 0, "import_scale": 1.0,
            "geometry": {"position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1]},
            "visible": True, "material": {"overrides": []},
            "mechanics": {"body_type": "dynamic"},
        }],
        "cameras": [], "active_camera_id": "",
    }
    save_scene({"project_path": str(root), "scene": state})
    parsed = parse_archive(str(root))

    assert parsed["scene"]["route"] == scene_id
    assert parsed["scene"]["actors"][0]["route"] == bundle["main"]
    assert parsed["scene"]["environment"]["sun_direction"] == [0.0, 1.0, 0.0]


def test_legacy_scene_ini_is_still_parseable(tmp_path):
    root = tmp_path / "legacy"
    root.mkdir()
    (root / "assets.manifest.json").write_text(
        '{"format":"corona_scene_assets","version":1,"bundles":[]}\n', encoding="utf-8")
    (root / "scene.ini").write_text(
        "[format]\ntype=corona_scene_folder\nversion=1\n\n"
        "[scene]\nname=Legacy\n\n"
        "[environment]\nsun_direction=1, 1, 1\n\n"
        "[actors]\n", encoding="utf-8")

    parsed = parse_archive(str(root))
    assert parsed["project"]["name"] == "Legacy"
    assert parsed["scene"]["route"] == "scene.ini"
