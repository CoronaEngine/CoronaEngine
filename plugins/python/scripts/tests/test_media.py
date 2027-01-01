"""Read-only scene snapshots validate their media and explicit interfaces.

A portable project archive does not carry media: the scene SDK has no medium concept, so the
format stopped storing one. Snapshots are external inputs, so they keep theirs.
"""
import unittest

from archive.errors import ArchiveParseError
from tests._support import MediaTestCase


class SnapshotMediaTests(MediaTestCase):
    def test_snapshot_keeps_valid_media_and_explicit_vacuum_interface(self):
        media = self.medium()
        actor = {"name": "glass", "medium_interface": {"inside": None, "outside": None}}
        actual = self.snapshot(media, [actor])["scene"]
        self.assertEqual(actual["media"], media)
        self.assertEqual(actual["actors"], [actor])


    def test_snapshot_rejects_dangling_interfaces_and_invalid_media(self):
        invalid = []
        for field, value in (("sigma_a", [-1, 0, 0]), ("sigma_s", [0, float("inf"), 0]),
                             ("scale", -.1), ("scale", True), ("scale", 1e300),
                             ("sigma_s", [1e300, 0, 0]), ("g", -1), ("id", "")):
            media = self.medium()
            media["mediums"][0][field] = value
            invalid.append(media)
        media = self.medium()
        media["mediums"][0].update(sigma_s=[1e30, 0, 0], scale=1e30)
        invalid.append(media)
        for field, value in (("inside", "missing"), ("object_to_world", [1] * 15),
                             ("shape", "sphere"), ("object_to_world", [0] * 16)):
            media = self.medium()
            media["boundaries"][0][field] = value
            invalid.append(media)
        invalid.extend([{"schema": True, "mediums": [], "boundaries": []},
                        {"schema": 2, "mediums": [], "boundaries": []},
                        {"schema": 1, "mediums": self.medium()["mediums"] * 2, "boundaries": []}])
        for media in invalid:
            with self.subTest(media=media), self.assertRaises(ArchiveParseError):
                self.snapshot(media)
        for interface in ({"inside": "missing", "outside": None}, {"inside": None}, None):
            with self.subTest(interface=interface), self.assertRaises(ArchiveParseError):
                self.snapshot(self.medium(), [{"medium_interface": interface}])


if __name__ == "__main__":
    unittest.main()
