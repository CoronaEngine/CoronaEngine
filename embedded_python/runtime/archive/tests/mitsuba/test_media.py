"""Mitsuba media import through the public scene archive contracts."""
import json
import unittest

from runtime.archive.errors import ArchiveParseError
from runtime.archive.external_scene import parse_external_scene
from runtime.archive.parser import parse_archive
from runtime.archive.project import create_project
from runtime.archive.writer import save_scene
from runtime.archive.tests._support import ENGINE_ROOT, MediaTestCase


class MitsubaMediaTests(MediaTestCase):
    def test_volumetric_caustic_keeps_medium_and_null_cube_separate_from_seven_surfaces(self):
        source = ENGINE_ROOT.parent / "CoronaTests/.workspace/downloads/mitsuba/original/volumetric-caustic/scene_v3.xml"
        if not source.is_file():
            self.skipTest("Original Mitsuba Volumetric Caustic asset is unavailable")
        result = parse_external_scene(source, cache_directory=self.root / "geometry")
        scene = result["scene"]
        media = scene["media"]
        self.assertEqual(media["schema"], 1)
        self.assertEqual(len(media["mediums"]), 1)
        fog = media["mediums"][0]
        self.assertEqual({k: v for k, v in fog.items() if k != "id"}, {
            "type": "homogeneous", "sigma_a": [0., 0., 0.], "sigma_s": [1., 1., 1.], "scale": .5, "g": 0.})
        self.assertEqual([v * fog["scale"] for v in fog["sigma_s"]], [.5, .5, .5])
        self.assertEqual(len(media["boundaries"]), 1)
        boundary = media["boundaries"][0]
        self.assertEqual({k: v for k, v in boundary.items() if k != "id"}, {
            "shape": "cube", "object_to_world": [2.5, 0., 0., 0., 0., 2.5, 0., 0.,
                                                   0., 0., 2.5, 0., 0., 0., 0., 1.],
            "inside": fog["id"], "outside": None})
        actors = {actor["name"]: actor for actor in scene["actors"]}
        self.assertEqual(set(actors), {"Floor", "Ceiling", "BackWall", "RightWall", "LeftWall", "Sphere", "Light"})
        self.assertTrue(all("medium_interface" not in actor for actor in actors.values()))
        self.assertEqual(actors["Sphere"]["transform"]["position"], [-.22827, 1.2, .152505])
        glass = actors["Sphere"]["material"]["principled"]
        self.assertEqual(glass["ior"], 1.5)
        self.assertEqual(glass["transmission"], 1.)
        self.assertEqual(actors["Light"]["material"]["principled"]["emission"], [541127., 381972., 127324.])
        camera = scene["cameras"][0]
        self.assertEqual(camera["position"], [-1.05697e-6, 1., 7.])
        self.assertEqual((camera["width"], camera["height"], camera["fov"]), (1024, 1024, 19.5))
        self.assertNotIn("MEDIUM_DEFERRED", {d["code"] for d in result["diagnostics"]})
        self.assertEqual(media, parse_external_scene(source, cache_directory=self.root / "geometry")["scene"]["media"])
        snapshot_path = self.root / "imported.snapshot.json"
        snapshot_path.write_text(json.dumps(result), encoding="utf-8")
        self.assertEqual(parse_archive(str(snapshot_path))["scene"], scene)
        project = self.root / "source-project"
        create_project({"path": str(project), "name": "Volumetric Caustic"})
        state = self.live_state(project)
        state["media"] = parse_archive(str(snapshot_path))["scene"]["media"]
        save_scene({"project_path": str(project), "scene": state})
        self.assertEqual(parse_archive(str(project))["scene"]["media"], media)


    def test_named_medium_and_hg_are_shared_by_null_boundary_and_explicit_surface(self):
        scene = self.xml('''<medium type="homogeneous" id="fog"><rgb name="sigma_a" value=".1,.2,.3"/>
            <rgb name="sigma_s" value=".4,.5,.6"/><float name="scale" value="2"/>
            <phase type="hg"><float name="g" value="-.3"/></phase></medium>
            <shape type="cube" id="bounds"><transform name="to_world"><translate x="3" y="4" z="5"/></transform>
            <bsdf type="null"/><ref name="interior" id="fog"/></shape>
            <shape type="sphere" id="surface"><ref name="exterior" id="fog"/></shape>
            <shape type="rectangle" id="unbound"/>''')["scene"]
        self.assertEqual(scene["media"]["mediums"], [{"id": "fog", "type": "homogeneous",
            "sigma_a": [.1, .2, .3], "sigma_s": [.4, .5, .6], "scale": 2., "g": -.3}])
        self.assertEqual(scene["media"]["boundaries"], [{"id": "bounds", "shape": "cube",
            "object_to_world": [1., 0., 0., 3., 0., 1., 0., 4., 0., 0., 1., 5., 0., 0., 0., 1.],
            "inside": "fog", "outside": None}])
        self.assertEqual(scene["actors"][0]["medium_interface"], {"inside": None, "outside": "fog"})
        self.assertNotIn("medium_interface", scene["actors"][1])


    def test_inline_albedo_coefficients_are_converted_without_applying_scale(self):
        scene = self.xml('''<shape type="cube"><bsdf type="null"/>
            <medium type="homogeneous" name="interior"><rgb name="albedo" value="0,.25,1"/>
            <rgb name="sigma_t" value="2,4,8"/><float name="scale" value=".25"/>
            <phase type="isotropic"/></medium></shape>''')["scene"]
        fog = scene["media"]["mediums"][0]
        self.assertEqual(fog["sigma_a"], [2., 3., 0.])
        self.assertEqual(fog["sigma_s"], [0., 1., 8.])
        self.assertEqual((fog["scale"], fog["g"]), (.25, 0.))
        self.assertEqual(scene["actors"], [])


    def test_homogeneous_defaults_match_mitsuba_extinction_and_albedo(self):
        fog = self.xml('<medium type="homogeneous" id="default-fog"/>')["scene"]["media"]["mediums"][0]
        self.assertEqual(fog["sigma_a"], [.25, .25, .25])
        self.assertEqual(fog["sigma_s"], [.75, .75, .75])
        self.assertEqual((fog["scale"], fog["g"]), (1., 0.))


    def test_missing_or_wrong_kind_medium_reference_is_rejected(self):
        for resource in ('', '<bsdf type="diffuse" id="missing"/>'):
            with self.subTest(resource=resource), self.assertRaises(ArchiveParseError):
                self.xml(resource + '<shape type="cube"><bsdf type="null"/><ref name="interior" id="missing"/></shape>')


    def test_invalid_medium_coefficients_and_phase_are_rejected(self):
        for fields in ('<rgb name="sigma_t" value="-1,1,1"/>',
                       '<rgb name="albedo" value="1.1,0,0"/>',
                       '<rgb name="sigma_a" value="nan,0,0"/>',
                       '<float name="scale" value="inf"/>', '<float name="scale" value="-1"/>',
                       '<phase type="hg"><float name="g" value="1"/></phase>',
                       '<phase type="hg"><float name="g" value="0.999999999"/></phase>',
                       '<rgb name="sigma_a" value="3e38"/><rgb name="sigma_s" value="3e38"/>',
                       '<rgb name="sigma_a" value="9e37"/><rgb name="sigma_s" value="9e37"/>'
                       '<float name="scale" value="2"/>',
                       '<phase type="rayleigh"/>', '<rgb name="sigma_s" value="1,2"/>',
                       '<rgb name="sigma_t" value="1"/><rgb name="sigma_a" value="1"/>',
                       '<string name="material" value="skin1"/>'):
            with self.subTest(fields=fields), self.assertRaises(ArchiveParseError):
                self.xml('<shape type="cube"><bsdf type="null"/><medium type="homogeneous" name="interior">'
                         + fields + '</medium></shape>')


    def test_unsupported_heterogeneous_media_are_explicit_errors_even_without_shape_use(self):
        for kind in ("heterogeneous", "heterogeneous_grid"):
            with self.subTest(kind=kind), self.assertRaises(ArchiveParseError) as raised:
                self.xml(f'<medium type="{kind}" id="density"/>')
            self.assertEqual(raised.exception.code, "MEDIUM_UNSUPPORTED")


    def test_unsupported_null_boundary_shape_is_not_silently_dropped(self):
        for kind in ("sphere", "cylinder"):
            with self.subTest(kind=kind), self.assertRaises(ArchiveParseError):
                self.xml(f'<shape type="{kind}"><bsdf type="null"/><medium type="homogeneous" name="interior"/></shape>')


    def test_null_shapes_without_a_medium_interface_have_no_renderable_geometry(self):
        scene = self.xml('<shape type="sphere"><bsdf type="null"/></shape>'
                         '<shape type="cube"><bsdf type="null"/></shape>')["scene"]
        self.assertEqual(scene["actors"], [])
        self.assertEqual(scene.get("media", {}).get("boundaries", []), [])


    def test_anonymous_group_instances_keep_distinct_deterministic_boundaries(self):
        source = '''<shape type="shapegroup" id="group"><shape type="cube" id="bounds">
            <bsdf type="null"/><medium type="homogeneous" name="interior"/></shape></shape>
            <shape type="instance"><ref id="group"/></shape>
            <shape type="instance"><transform name="to_world"><translate x="4"/></transform><ref id="group"/></shape>'''
        media = self.xml(source)["scene"]["media"]
        self.assertEqual(len(media["mediums"]), 1)
        self.assertEqual(len(media["boundaries"]), 2)
        self.assertNotEqual(media["boundaries"][0]["id"], media["boundaries"][1]["id"])
        self.assertEqual([b["object_to_world"][3] for b in media["boundaries"]], [0., 4.])
        self.assertEqual(media, self.xml(source)["scene"]["media"])



if __name__ == "__main__":
    unittest.main()
