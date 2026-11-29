"""PBRT homogeneous coefficients and transport-only mesh interfaces."""
from pathlib import Path

from ..errors import ArchiveParseError

from ..mediums import empty_media, validate_media
from runtime.archive import transforms as tr


class PbrtMedia:
    def __init__(self):
        self.media = empty_media()
        self.ids = set()

    def define(self, name, props):
        if not name or name in self.ids:
            raise ValueError('Medium requires a unique nonempty name')
        if props.get('type') != ['homogeneous']:
            raise ValueError('Only homogeneous PBRT media are supported')
        unknown = props.keys() - {'type', 'sigma_a', 'sigma_s', 'scale', 'g'}
        if unknown:
            raise ValueError('Unsupported homogeneous medium parameters: ' + ', '.join(sorted(unknown)))

        def coefficient(key):
            values = props.get(key, ['1'])
            kind = props.types.get(key, 'spectrum')
            if (kind == 'rgb' and len(values) == 3) or (kind == 'spectrum' and len(values) == 1):
                return [float(v) for v in (values * 3 if len(values) == 1 else values)]
            raise ValueError(f'Medium {key} requires constant RGB or a scalar spectrum')

        def scalar(key, default):
            values = props.get(key, [default])
            if len(values) != 1 or props.types.get(key, 'float') != 'float':
                raise ValueError(f'Medium {key} requires one float')
            return float(values[0])

        medium = dict(id=name, type='homogeneous', sigma_a=coefficient('sigma_a'),
                      sigma_s=coefficient('sigma_s'), scale=scalar('scale', 1), g=scalar('g', 0))
        validate_media(dict(schema=1, mediums=[medium], boundaries=[]))
        self.media['mediums'].append(medium)
        self.ids.add(name)

    def interface(self, names):
        if len(names) != 2:
            raise ValueError('MediumInterface requires interior and exterior names')
        if any(name and name not in self.ids for name in names):
            raise ValueError('Unknown PBRT medium reference')
        return dict(zip(('inside', 'outside'), (name or None for name in names)))

    def boundary(self, mesh, matrix, interface, reverse):
        mesh = Path(mesh).resolve()
        if not mesh.is_file():
            raise ArchiveParseError("RESOURCE_NOT_FOUND", f"Geometry file does not exist: {mesh}", path=str(mesh))
        self.media['boundaries'].append(dict(id=f'pbrt-boundary-{len(self.media["boundaries"])+1}',
            mesh=str(mesh), object_to_world=tr.affine(matrix), flip_normals=reverse, **interface))
