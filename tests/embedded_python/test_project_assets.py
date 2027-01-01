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


def test_repeated_saves_do_not_import_the_asset_store(tmp_path, monkeypatch):
    # The live scene keeps using legacy absolute paths until it is reopened.
    assets = tmp_path / "assets"
    (assets / "textures").mkdir(parents=True)
    (assets / "textures/leaf.png").write_bytes(b"tex")
    for name in ("palm.obj", "shard.obj"):
        (assets / name).write_text("o tree", encoding="utf-8")
    staged = []
    stage = project_service.asset_store._stage_bundle

    def count(*args, **kwargs):
        staged.append(args[3][0]["relative"])
        return stage(*args, **kwargs)

    monkeypatch.setattr(project_service.asset_store, "_stage_bundle", count)
    snapshots = []
    for _ in range(3):
        actors = [{"route": str(assets / "palm.obj")}, {"route": "assets/shard.obj"},
                  {"route": "assets/palm.obj"}]
        project_service.persist_asset_routes(tmp_path, actors)
        assert actors[0]["route"] == actors[2]["route"]
        assert all((tmp_path / actor["route"]).is_file() for actor in actors)
        snapshots.append((actors, (assets / "index.json").read_bytes()))
    assert snapshots[0] == snapshots[1] == snapshots[2]
    assert len(list((assets / "objects").rglob("shard.obj"))) == 1
    assert not list((assets / "objects").rglob("index.json"))
    assert len(list((assets / "objects").rglob("leaf.png"))) == 1
    assert staged.count("palm.obj") == 3


def test_same_source_names_in_unrelated_directories_are_preserved(tmp_path):
    source = tmp_path / "source"
    (source / "objects").mkdir(parents=True)
    (source / "objects/surface.mtl").write_bytes(b"material")
    (source / "index.json").write_bytes(b"{}")
    (source / "tree.obj").write_bytes(b"tree")
    actors = [{"route": str(source / "tree.obj")}]
    project = tmp_path / "project"
    project_service.persist_asset_routes(project, actors)
    bundle = (project / actors[0]["route"]).parent
    assert (bundle / "objects/surface.mtl").is_file() and (bundle / "index.json").is_file()
