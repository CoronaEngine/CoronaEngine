import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import project_service  # noqa: E402


def test_external_assets_are_published_with_a_manifest(tmp_path):
    source = tmp_path / "external" / "palm"
    (source / "textures").mkdir(parents=True)
    (source / "Palm_01.obj").write_text("o palm\n", encoding="utf-8")
    (source / "textures" / "leaf.png").write_bytes(b"png")
    project = tmp_path / "project"
    (project / "assets").mkdir(parents=True)

    actors = [{"route": str(source / "Palm_01.obj")}, {"route": ""}]
    project_service.persist_asset_routes(project, actors)

    route = actors[0]["route"]
    assert route.startswith("assets/objects/Models/")
    assert (project / route).is_file()
    assert actors[1]["route"] == ""
    manifest = json.loads((project / "assets/index.json").read_text(encoding="utf-8"))
    listed = {entry["path"] for bundle in manifest["bundles"] for entry in bundle["files"]}
    assert route in listed
    assert any(path.endswith("textures/leaf.png") for path in listed)
    assert manifest["bundles"][0]["main"] == route


def test_legacy_project_routes_are_published_into_the_store(tmp_path):
    project = tmp_path / "project"
    asset = project / "assets" / "palm.obj"
    asset.parent.mkdir(parents=True)
    asset.write_text("o palm\n", encoding="utf-8")

    actors = [{"route": str(asset)}]
    project_service.persist_asset_routes(project, actors)
    assert actors[0]["route"].startswith("assets/objects/Models/")
    assert (project / actors[0]["route"]).is_file()
