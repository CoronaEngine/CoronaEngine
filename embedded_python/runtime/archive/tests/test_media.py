"""Shared media snapshot validation and archive persistence."""
import json
import unittest

from runtime.archive.errors import ArchiveParseError
from runtime.archive.parser import parse_archive
from runtime.archive.project import create_project, validate_project
from runtime.archive.writer import save_scene
from runtime.archive.tests._support import MediaTestCase


class MediaArchiveTests(MediaTestCase):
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


    def test_save_reopen_preserves_media_and_distinguishes_absent_from_explicit_interface(self):
        project = self.root / "project"
        create_project({"path": str(project), "name": "Media"})
        path = project / "scene.ini"
        with path.open("a", encoding="utf-8") as stream:
            stream.write('\n[media]\ndata=' + json.dumps(self.medium()) + '\n')
        # Add legacy surface entries to obtain the full real archive actor contract.
        text = path.read_text(encoding="utf-8").replace('[actors]', '[actors]\nglass.name=Glass\nplain.name=Plain\n'
                    'glass.medium_interface={"inside":null,"outside":"fog"}')
        path.write_text(text, encoding="utf-8")
        state = self.live_state(project)
        self.assertEqual(state["media"], self.medium())
        actors = {a["name"]: a for a in state["actors"]}
        self.assertEqual(actors["Glass"]["medium_interface"], {"inside": None, "outside": "fog"})
        self.assertNotIn("medium_interface", actors["Plain"])
        for actor in state["actors"]:
            actor["geometry"] = actor["transform"]
            actor["entity_id"] = actor["runtime_entity_id"]
            actor["authored_optics"] = actor["optics"]
            actor["material"]["texture"] = ""
        state["media"]["mediums"][0]["scale"] = 3.
        save_scene({"project_path": str(project), "scene": state})
        reopened = parse_archive(str(project))["scene"]
        self.assertEqual(reopened["media"], state["media"])
        reopened_actors = {a["name"]: a for a in reopened["actors"]}
        self.assertEqual(reopened_actors["Glass"]["medium_interface"], {"inside": None, "outside": "fog"})
        self.assertNotIn("medium_interface", reopened_actors["Plain"])
        # Removing a formerly explicit interface must remove its persisted field.
        del actors["Glass"]["medium_interface"]
        save_scene({"project_path": str(project), "scene": state, "actors_only": True})
        self.assertTrue(all("medium_interface" not in a for a in parse_archive(str(project))["scene"]["actors"]))
        self.assertEqual(parse_archive(str(project))["scene"]["media"], state["media"])


    def test_portable_project_validation_rejects_dangling_media_without_modifying_file(self):
        project = self.root / "project"
        create_project({"path": str(project), "name": "Bad media"})
        path = project / "scene.ini"
        media = self.medium()
        media["boundaries"][0]["inside"] = "missing"
        with path.open("a", encoding="utf-8") as stream:
            stream.write('\n[media]\ndata=' + json.dumps(media) + '\n')
        before = path.read_bytes()
        self.assertFalse(validate_project({"path": str(project)})["ok"])
        with self.assertRaises(ArchiveParseError):
            parse_archive(str(project))
        self.assertEqual(path.read_bytes(), before)


    def test_invalid_media_save_preserves_previous_portable_scene(self):
        project = self.root / "project"
        create_project({"path": str(project), "name": "Unchanged"})
        path = project / "scene.ini"
        before = path.read_bytes()
        state = self.live_state(project)
        state["media"] = self.medium()
        state["media"]["boundaries"][0]["inside"] = "missing"
        with self.assertRaises(ArchiveParseError):
            save_scene({"project_path": str(project), "scene": state})
        self.assertEqual(path.read_bytes(), before)



if __name__ == "__main__":
    unittest.main()
