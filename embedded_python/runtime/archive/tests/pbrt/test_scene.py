"""PBRT scene import retains graphics state and explicit unsupported-media diagnostics."""
from runtime.archive.pbrt import read_scene


def test_include_and_instance_preserve_material_and_transform(tmp_path):
    (tmp_path / "object.pbrt").write_text('''
ObjectBegin "ball"
Material "diffuse" "rgb reflectance" [.2 .4 .6]
Shape "sphere"
ObjectEnd
''', encoding="utf-8")
    source = tmp_path / "scene.pbrt"
    source.write_text('''
Film "rgb" "integer xresolution" [320] "integer yresolution" [240]
Camera "perspective" "float fov" [45]
WorldBegin
Include "object.pbrt"
Translate 1 2 3
ObjectInstance "ball"
''', encoding="utf-8")

    result = read_scene(source, cache_directory=tmp_path / "geometry")

    assert result["geometry_counts"] == {"sphere": 1}
    actor, = result["scene"]["actors"]
    assert actor["transform"]["position"] == [1., 2., 3.]
    assert actor["material"]["principled"]["base_color"] == [.2, .4, .6]
    camera, = result["scene"]["cameras"]
    assert (camera["width"], camera["height"], camera["fov"]) == (320, 240, 45.)


def test_medium_directives_keep_explicit_deferred_diagnostic(tmp_path):
    source = tmp_path / "scene.pbrt"
    source.write_text('''
WorldBegin
MakeNamedMedium "fog" "string type" ["homogeneous"]
MediumInterface "fog" ""
Shape "sphere"
''', encoding="utf-8")

    result = read_scene(source, cache_directory=tmp_path / "geometry")

    warnings = [item for item in result["diagnostics"] if item["code"] == "MEDIUM_DEFERRED"]
    assert sum(item["count"] for item in warnings) == 2
    assert all(item["requires_confirmation"] for item in warnings)
    assert "media" not in result["scene"]
    assert len(result["scene"]["actors"]) == 1
