"""Mesh media validation, independent of legacy cube fixtures."""
from archive.errors import ArchiveParseError
from tests._support import MediaTestCase


class MeshMediaArchiveTests(MediaTestCase):
    def mesh_medium(self, extension="obj"):
        media = self.medium()
        boundary = media["boundaries"][0]
        del boundary["shape"]
        boundary["mesh"] = str(self.root / ("boundary." + extension))
        return media

    def test_snapshot_preserves_mesh_and_optional_normal_flip(self):
        for extension in ("obj", "ply", "PLY"):
            for flip in (None, False, True):
                with self.subTest(extension=extension, flip=flip):
                    media = self.mesh_medium(extension)
                    if flip is not None:
                        media["boundaries"][0]["flip_normals"] = flip
                    actor = {"name": "glass", "medium_interface": {"inside": None, "outside": "fog"}}
                    actual = self.snapshot(media, [actor])["scene"]
                    self.assertEqual(actual["media"], media)
                    self.assertEqual(actual["actors"], [actor])

    def test_snapshot_rejects_invalid_mesh_boundary_fields(self):
        for field, value in (("mesh", "relative.obj"), ("mesh", ""), ("mesh", 5),
                             ("mesh", str(self.root / "boundary.fbx")),
                             ("mesh", str(self.root / "boundary\0.obj")),
                             ("flip_normals", 1), ("shape", "cube"),
                             ("inside", "missing"), ("object_to_world", [0] * 16)):
            with self.subTest(field=field, value=value):
                media = self.mesh_medium()
                media["boundaries"][0][field] = value
                with self.assertRaises(ArchiveParseError):
                    self.snapshot(media)
