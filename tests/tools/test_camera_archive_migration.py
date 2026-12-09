"""A camera row is the SDK pose and nothing else; older camera keys are neither read nor written."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

from archive.parser import parse_archive
from archive.writer import save_scene

MANIFEST = '{"format":"corona_scene_assets","version":1,"bundles":[]}'
POSE_KEYS = ["forward", "fov", "id", "position", "world_up"]


def _save(root, scene):
    return save_scene({"project_path": str(root), "scene": {
        "id": scene["route"], "active_camera_id": scene["active_camera_id"],
        "cameras": scene["cameras"], "actors": [],
        "sun": {"direction": scene["environment"]["sun_direction"]},
        "physics": scene["environment"]["physics"],
    }})


def test_legacy_camera_keys_are_not_read_or_written(tmp_path):
    path = tmp_path / "scene.ini"
    (tmp_path / "assets.manifest.json").write_text(MANIFEST, encoding="utf-8")
    path.write_text(
        "[format]\ntype=corona_scene_folder\nversion=1\n"
        "[sun]\nenabled=true\nsun_direction=0, 1, 0\n"
        "[camera]\ncount=3\n"
        "camera0.render_backend=native\ncamera0.vision_render_mode=restir\n"
        "camera0.view_x=120\ncamera0.width=1920\ncamera0.deletable=true\n"
        "camera1.vision_denoiser=reblur\ncamera2.custom_setting=preserved\n",
        encoding="utf-8")

    scene = parse_archive(str(path))["scene"]
    assert [sorted(camera) for camera in scene["cameras"]] == [POSE_KEYS] * 3

    _save(tmp_path, scene)

    text = path.read_text(encoding="utf-8")
    for gone in ("render_backend", "vision_render_mode", "vision_denoiser", "view_x",
                 "width", "deletable", "custom_setting", "enabled = true"):
        assert gone not in text
    assert parse_archive(str(path))["scene"]["cameras"] == scene["cameras"]
