"""PBRT homogeneous media retain coefficients, graphics state and null interfaces."""
from pathlib import Path

import pytest

from runtime.archive.pbrt import read_scene
from runtime.archive.parser import parse_archive


def read(tmp_path, text):
    source = tmp_path / 'scene.pbrt'
    source.write_text(text, encoding='utf-8')
    return read_scene(source, cache_directory=tmp_path / 'geometry')


def test_homogeneous_defaults_and_scalar_coefficients(tmp_path):
    scene = read(tmp_path, '''WorldBegin
MakeNamedMedium "default" "string type" "homogeneous"
MakeNamedMedium "fog" "string type" "homogeneous" "spectrum sigma_a" .2
 "rgb sigma_s" [.4 .5 .6] "float scale" 2 "float g" -.3
MediumInterface "fog" "default"
Shape "sphere"
''')['scene']
    assert scene['media']['mediums'] == [
        dict(id='default', type='homogeneous', sigma_a=[1.]*3, sigma_s=[1.]*3, scale=1., g=0.),
        dict(id='fog', type='homogeneous', sigma_a=[.2]*3, sigma_s=[.4,.5,.6], scale=2., g=-.3)]
    assert scene['actors'][0]['medium_interface'] == dict(inside='fog', outside='default')


def test_mesh_media_validation_preserves_existing_cube_archives(tmp_path):
    from runtime.archive.mediums import validate_media
    from runtime.archive.transforms import identity

    media = dict(schema=1, mediums=[], boundaries=[dict(id='legacy', shape='cube',
        object_to_world=identity(), inside=None, outside=None)])
    assert validate_media(media) == media
    media['boundaries'][0]['mesh'] = str(tmp_path / 'boundary.obj')
    with pytest.raises(ValueError):
        validate_media(media)


def test_interfaces_follow_attributes_transform_scope_and_instances(tmp_path):
    result = read(tmp_path, '''WorldBegin
MakeNamedMedium "fog" "string type" "homogeneous"
AttributeBegin
MediumInterface "fog" ""
ObjectBegin "ball"
Shape "sphere"
ObjectEnd
AttributeEnd
MediumInterface "" "fog"
Translate 2 0 0
ObjectInstance "ball"
TransformBegin
MediumInterface "fog" "fog"
TransformEnd
Shape "sphere"
MediumInterface "" ""
Shape "sphere"
''')
    actors = result['scene']['actors']
    assert actors[0]['medium_interface'] == dict(inside='fog', outside=None)
    assert actors[0]['transform']['position'] == [2.,0.,0.]
    assert 'medium_interface' not in actors[1]
    assert 'medium_interface' not in actors[2]
    assert not result['diagnostics']


def test_null_mesh_preserves_transform_and_reverse_orientation(tmp_path):
    scene = read(tmp_path, '''WorldBegin
MakeNamedMedium "fog" "string type" "homogeneous"
MediumInterface "fog" ""
Material "interface"
Translate 3 4 5
ReverseOrientation
Shape "trianglemesh" "point3 P" [0 0 0 2 0 0 0 2 0 2 2 0] "integer indices" [0 1 2 1 3 2]
''')['scene']
    assert scene['actors'] == []
    boundary, = scene['media']['boundaries']
    assert 'shape' not in boundary
    assert boundary['flip_normals'] is True
    assert (boundary['inside'], boundary['outside']) == ('fog', None)
    assert boundary['object_to_world'] == [1.,0.,0.,3.,0.,1.,0.,4.,0.,0.,1.,5.,0.,0.,0.,1.]
    mesh = Path(boundary['mesh'])
    assert mesh.is_absolute() and mesh.is_file()
    assert len([line for line in mesh.read_text().splitlines() if line.startswith('f ')]) == 2


def test_null_mesh_keeps_authored_normals_for_native_orientation(tmp_path):
    scene = read(tmp_path, '''WorldBegin
MakeNamedMedium "fog" "string type" "homogeneous"
MediumInterface "fog" ""
Material "interface"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
 "normal N" [0 0 -1 0 .6 -.8 .6 0 -.8] "integer indices" [0 1 2]
''')['scene']
    boundary, = scene['media']['boundaries']
    assert boundary['object_to_world'][10] == 1.
    normals = [list(map(float, line.split()[1:])) for line in Path(boundary['mesh']).read_text().splitlines()
               if line.startswith('vn ')]
    assert normals == [[0, 0, -1], [0, .6, -.8], [.6, 0, -.8]]


@pytest.mark.parametrize('shape', ['sphere', 'disk', 'plymesh'])
def test_null_primitives_and_ply_are_one_mesh_per_instance(tmp_path, shape):
    ply = tmp_path / 'boundary.ply'
    ply.write_text('ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\n'
                   'property float z\nelement face 1\nproperty list uchar int vertex_indices\n'
                   'end_header\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n')
    declaration = f'Shape "{shape}"' + (' "string filename" "boundary.ply"' if shape == 'plymesh' else '')
    scene = read(tmp_path, '''WorldBegin
MakeNamedMedium "fog" "string type" "homogeneous"
AttributeBegin
MediumInterface "fog" ""
Material "interface"
ObjectBegin "boundary"
Translate 0 2 0
ReverseOrientation
''' + declaration + '''
ObjectEnd
AttributeEnd
ObjectInstance "boundary"
Translate 4 0 0
ReverseOrientation
ObjectInstance "boundary"
''')['scene']
    assert scene['actors'] == []
    a, b = scene['media']['boundaries']
    assert a['id'] != b['id']
    assert a['mesh'] == b['mesh']
    assert Path(a['mesh']).is_file()
    assert a['object_to_world'][3:12:4] == [0., 2., 0.]
    assert b['object_to_world'][3:12:4] == [4., 2., 0.]
    assert a['flip_normals'] is b['flip_normals'] is True
    assert a['inside'] == b['inside'] == 'fog'
    if shape == 'plymesh':
        assert Path(a['mesh']) == ply


def test_import_restores_boundary_interface_and_orientation(tmp_path):
    (tmp_path / 'import.pbrt').write_text('''MediumInterface "" "fog"
Translate 9 0 0
ReverseOrientation
Shape "disk"
''')
    scene = read(tmp_path, '''WorldBegin
MakeNamedMedium "fog" "string type" "homogeneous"
MediumInterface "fog" ""
Material "interface"
Import "import.pbrt"
Shape "sphere"
''')['scene']
    a, b = scene['media']['boundaries']
    assert (a['inside'], a['outside'], a['flip_normals']) == (None, 'fog', True)
    assert (b['inside'], b['outside'], b['flip_normals']) == ('fog', None, False)
    assert [a['object_to_world'][3], b['object_to_world'][3]] == [9., 0.]


@pytest.mark.parametrize('declaration', [
    '"string type" "uniformgrid"',
    '"string type" "homogeneous" "float scale" -1',
    '"string type" "homogeneous" "float g" 1',
    '"string type" "homogeneous" "rgb sigma_s" [1 -1 1]',
    '"string type" "homogeneous" "spectrum sigma_s" [400 .1 700 .5]',
    '"string type" "homogeneous" "rgb Le" [1 1 1]',
    '"string type" "homogeneous" "string preset" "Apple"',
])
def test_unsupported_or_invalid_media_are_rejected(tmp_path, declaration):
    with pytest.raises(ValueError):
        read(tmp_path, 'WorldBegin\nMakeNamedMedium "fog" ' + declaration)


@pytest.mark.parametrize('body', [
    'MediumInterface "missing" ""\nShape "sphere"',
    'MakeNamedMedium "fog" "string type" "homogeneous"\nMakeNamedMedium "fog" "string type" "homogeneous"',
    'MakeNamedMedium "fog" "string type" "homogeneous"\nMediumInterface "fog"',
    'MakeNamedMedium "fog" "string type" "homogeneous"\nMediumInterface "fog" ""\nMaterial "interface"\nShape "sphere" "float alpha" 1',
    'MakeNamedMedium "fog" "string type" "homogeneous"\nMediumInterface "fog" ""\nMaterial "interface"\nShape "trianglemesh" "point3 P" [0 0 0 1 0 0 2 0 0] "integer indices" [0 1 3]',
])
def test_bad_references_and_unsupported_boundaries_fail(tmp_path, body):
    with pytest.raises(ValueError):
        read(tmp_path, 'WorldBegin\n' + body)


def test_original_volumetric_caustic_keeps_front_boundary_and_surface_media(tmp_path):
    root = Path(__file__).resolve().parents[5]
    source = root / '.workspace/downloads/pbrt4/scenes/volumetric-caustic/volumetric-caustic/scene-v4.pbrt'
    if not source.exists():
        pytest.skip('Original PBRT v4 Volumetric Caustic asset is unavailable')
    result = read_scene(source, cache_directory=tmp_path / 'geometry')
    scene = result['scene']
    assert scene['media']['mediums'] == [dict(id='gas',type='homogeneous',sigma_a=[0.]*3,sigma_s=[1.]*3,scale=1.,g=0.)]
    assert len(scene['actors']) == 7
    assert len(scene['media']['boundaries']) == 1
    assert all(Path(b['mesh']).is_file() and b['inside']=='gas' and b['outside'] is None for b in scene['media']['boundaries'])
    assert sum(a.get('medium_interface') == dict(inside=None,outside='gas') for a in scene['actors']) == 2
    assert not result['diagnostics']
    import json
    snapshot = tmp_path / 'scene.snapshot.json'
    snapshot.write_text(json.dumps(result),encoding='utf-8')
    assert parse_archive(str(snapshot))['scene']['media'] == scene['media']
