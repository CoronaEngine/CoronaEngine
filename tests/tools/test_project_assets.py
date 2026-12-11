import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import project_service  # noqa: E402


def test_external_assets_are_copied_and_routes_become_relative(tmp_path):
    source = tmp_path / "external" / "palm"
    source.mkdir(parents=True)
    (source / "Palm_01.obj").write_text("o palm\n", encoding="utf-8")
    (source / "Palm_01.mtl").write_text("newmtl leaf\n", encoding="utf-8")
    project = tmp_path / "project"
    (project / "assets").mkdir(parents=True)

    actors = [{"route": str(source / "Palm_01.obj")}, {"route": ""}]
    project_service.persist_asset_routes(project, actors)

    assert actors[0]["route"].startswith("assets/imported/")
    assert (project / actors[0]["route"]).is_file()
    assert (project / actors[0]["route"]).read_text(encoding="utf-8") == "o palm\n"
    assert (project / actors[0]["route"]).parent.joinpath("Palm_01.mtl").is_file()
    assert actors[1]["route"] == ""


def test_routes_inside_the_project_are_only_relativized(tmp_path):
    project = tmp_path / "project"
    asset = project / "assets" / "palm.obj"
    asset.parent.mkdir(parents=True)
    asset.write_text("o palm\n", encoding="utf-8")

    actors = [{"route": str(asset)}]
    project_service.persist_asset_routes(project, actors)
    assert actors[0]["route"] == "assets/palm.obj"
