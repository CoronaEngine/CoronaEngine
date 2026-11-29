"""Media import and persistence exercise the public scene archive contracts."""

import json
import tempfile
import unittest
from pathlib import Path

from runtime.archive.external_scene import parse_external_scene
from runtime.archive.parser import parse_archive


ENGINE_ROOT = Path(__file__).resolve().parents[4]
TEST_ROOT = ENGINE_ROOT / ".workspace/tmp/scene-parser-packages/media"
IDENTITY = [1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.]


class MediaTestCase(unittest.TestCase):
    def setUp(self):
        TEST_ROOT.mkdir(parents=True, exist_ok=True)
        self.temporary = tempfile.TemporaryDirectory(prefix="import-", dir=TEST_ROOT)
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)


    def xml(self, content):
        path = self.root / "scene.xml"
        path.write_text('<scene version="3.0.0">' + content + '</scene>', encoding="utf-8")
        return parse_external_scene(path, cache_directory=self.root / "geometry")


    def medium(self):
        return {"schema": 1, "mediums": [{"id": "fog", "type": "homogeneous",
                "sigma_a": [.1, .2, .3], "sigma_s": [.4, .5, .6], "scale": .5, "g": .2}],
                "boundaries": [{"id": "bounds", "shape": "cube", "object_to_world": IDENTITY,
                                "inside": "fog", "outside": None}]}


    def snapshot(self, media, actors=None):
        path = self.root / "scene.snapshot.json"
        path.write_text(json.dumps({"schema_version": 1, "read_only": True,
                                   "scene": {"media": media, "actors": actors or [], "cameras": []}}),
                        encoding="utf-8")
        return parse_archive(str(path))


    def live_state(self, root):
        state = parse_archive(str(root))["scene"]
        state.update(id="scene.ini", physics={}, sun={"enabled": False, "direction": [1, 1, 1]},
                     grid={"enabled": False}, script="")
        return state
