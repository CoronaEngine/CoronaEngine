"""Deterministic derived OBJ files; source assets are never copied or modified."""
from __future__ import annotations

import hashlib
import logging
import math
import os
from pathlib import Path
import sys
import tempfile

_log = logging.getLogger(__name__)


def cache_root():
    override = os.environ.get("CORONA_SCENE_CACHE_DIR")
    if override:
        return Path(override)
    # The per-user tree is not reliably writable for the editor process (CEF reports the same
    # `AppData\Local\CoronaEngine` subtree as unwritable), so derived geometry lives beside the
    # executable, which the engine already writes logs and CEF data into.
    executable_dir = Path(sys.executable).resolve().parent
    if executable_dir.is_dir():
        return executable_dir / "cache" / "scene_geometry_v1"
    return Path(tempfile.gettempdir()) / "CoronaEngine" / "cache" / "scene_geometry_v1"


def write_obj(positions, indices, normals=None, uvs=None, *, directory=None):
    positions = list(positions)
    indices = list(indices)
    normals, uvs = list(normals or []), list(uvs or [])
    if not positions or len(indices) % 3 or not indices:
        raise ValueError("Triangle mesh requires vertices and complete triangles")
    for values, width, label in ((positions, 3, "positions"), (normals, 3, "normals"), (uvs, 2, "UVs")):
        if values and (len(values) != len(positions) or any(len(v) != width or not all(math.isfinite(x) for x in v) for v in values)):
            raise ValueError(f"Invalid mesh {label}")
    if any(type(i) is not int or i < 0 or i >= len(positions) for i in indices):
        raise ValueError("Triangle index is out of bounds")
    root = Path(directory) if directory is not None else cache_root()
    log = _log
    log.info("event=geometry_cache.write.begin root=%s", root)
    root.mkdir(parents=True, exist_ok=True)
    log.info("event=geometry_cache.write.dir_ready root=%s", root)
    # Build the exact bytes, then hash them. No `tempfile.mkstemp`: inside the embedded
    # interpreter that call blocked forever between mkdir and the file existing, and the cache
    # name can be derived from the content instead of a random one.
    chunks = []

    def emit(line):
        chunks.append((line + "\n").encode("ascii"))

    emit("# Corona derived geometry v1")
    for prefix, values in (("v", positions), ("vt", uvs), ("vn", normals)):
        for row in values:
            emit(prefix + " " + " ".join(format(x, ".17g") for x in row))

    def corner(i):
        n = str(i + 1)
        return n + (("/" + n) if uvs else ("/" if normals else "")) + (("/" + n) if normals else "")

    for start in range(0, len(indices), 3):
        emit("f " + " ".join(corner(i) for i in indices[start:start+3]))
    payload = b"".join(chunks)
    log.info("event=geometry_cache.write.bytes bytes=%d", len(payload))
    target = root / (hashlib.sha256(payload).hexdigest() + ".obj")
    if not target.is_file():
        temporary = target.with_suffix(".obj.tmp")
        with open(temporary, "wb") as stream:
            stream.write(payload)
        os.replace(temporary, target)
    log.info("event=geometry_cache.write.done target=%s", target)
    return target


def primitive(kind, *, radius=1.0, inner_radius=0.0, height=0.0,
              zmin=None, zmax=None, phimax=360.0, segments=64, rings=32, directory=None):
    if segments < 3 or rings < 2:
        raise ValueError("Insufficient primitive tessellation")
    if kind == "rectangle":
        return write_obj([(-1,-1,0), (1,-1,0), (1,1,0), (-1,1,0)],
                         [0,1,2,0,2,3], [(0,0,1)]*4, [(0,0),(1,0),(1,1),(0,1)], directory=directory)
    if kind == "cube":
        p, n, uv, ix = [], [], [], []
        for normal, u, v in [((1,0,0),(0,1,0),(0,0,1)), ((-1,0,0),(0,-1,0),(0,0,1)),
                              ((0,1,0),(-1,0,0),(0,0,1)), ((0,-1,0),(1,0,0),(0,0,1)),
                              ((0,0,1),(1,0,0),(0,1,0)), ((0,0,-1),(-1,0,0),(0,1,0))]:
            base = len(p)
            for a, b in ((-1,-1),(1,-1),(1,1),(-1,1)):
                p.append(tuple(normal[k]+a*u[k]+b*v[k] for k in range(3)))
                n.append(normal)
                uv.append(((a+1)/2,(b+1)/2))
            ix.extend(base+i for i in (0,1,2,0,2,3))
        return write_obj(p, ix, n, uv, directory=directory)
    if not all(math.isfinite(x) for x in (radius, inner_radius, height, phimax)) or radius <= 0 or not 0 < phimax <= 360:
        raise ValueError("Invalid primitive dimensions")
    p, n, uv, ix = [], [], [], []
    phi = math.radians(phimax)
    if kind == "disk":
        if not 0 <= inner_radius < radius:
            raise ValueError("Invalid disk inner radius")
        for j, r in enumerate((inner_radius, radius)):
            for i in range(segments+1):
                a = phi*i/segments
                p.append((r*math.cos(a), r*math.sin(a), height))
                n.append((0,0,1))
                uv.append((i/segments, 1-j))
        for i in range(segments):
            a, b = i, i+segments+1
            ix.extend((a,b,b+1))
            if inner_radius > 0:
                ix.extend((a,b+1,a+1))
    elif kind == "sphere":
        if any(x is not None and not math.isfinite(x) for x in (zmin, zmax)):
            raise ValueError("Invalid sphere clipping range")
        zmin = max(-radius, -radius if zmin is None else zmin)
        zmax = min(radius, radius if zmax is None else zmax)
        if not math.isfinite(zmin+zmax) or zmin >= zmax:
            raise ValueError("Invalid sphere clipping range")
        lo, hi = math.acos(zmax/radius), math.acos(zmin/radius)
        for j in range(rings+1):
            t = lo + (hi-lo)*j/rings
            for i in range(segments+1):
                a = phi*i/segments
                normal = (math.sin(t)*math.cos(a), math.sin(t)*math.sin(a), math.cos(t))
                p.append(tuple(radius*x for x in normal))
                n.append(normal)
                uv.append((i/segments, t/math.pi))
        for j in range(rings):
            for i in range(segments):
                a = j*(segments+1)+i
                b = a+segments+1
                if j != 0 or zmax < radius:
                    ix.extend((a,b,a+1))
                if j != rings-1 or zmin > -radius:
                    ix.extend((a+1,b,b+1))
    else:
        raise ValueError(f"Unsupported primitive: {kind}")
    return write_obj(p, ix, n, uv, directory=directory)


def spotlight(inner_angle, outer_angle, *, length=.02, segments=64, directory=None):
    """Return an emissive disk and a watertight, open-front absorbing housing.

    Both angles are half angles. A finite disk and front aperture approximate
    the source falloff by visibility; no angular emission shader is needed.
    """
    if not all(math.isfinite(x) for x in (inner_angle, outer_angle, length)) or not 0 <= inner_angle <= outer_angle < 89 or length <= 0:
        raise ValueError("Spot requires 0 <= inner <= outer < 89 degrees and a positive length")
    inner, outer = math.tan(math.radians(inner_angle)), math.tan(math.radians(outer_angle))
    radius = max(length * (outer-inner)/2, length * 1e-3)
    aperture = max(length * (outer+inner)/2, radius * 1.01)
    thickness = length * .025
    back = max(radius * 1.05, aperture * .25)
    # Closed meridian: outside, front rim, inner cavity, inner back, rear cap.
    profile = [(-thickness, back+thickness), (length, aperture+thickness),
               (length, aperture), (-thickness*.25, back),
               (-thickness*.25, 0.), (-thickness, 0.)]
    positions, normals, indices = [], [], []
    def triangle(a,b,c):
        u, v = [b[i]-a[i] for i in range(3)], [c[i]-a[i] for i in range(3)]
        n = [u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]]
        size = math.sqrt(sum(x*x for x in n))
        if size < 1e-20:
            return
        start = len(positions)
        positions.extend((a,b,c))
        normals.extend([[x/size for x in n]]*3)
        indices.extend((start,start+1,start+2))
    for j in range(len(profile)):
        z0,r0 = profile[j]
        z1,r1 = profile[(j+1)%len(profile)]
        for i in range(segments):
            p,q = 2*math.pi*i/segments, 2*math.pi*((i+1)%segments)/segments
            a,b,c,d = ((r0*math.cos(p),r0*math.sin(p),z0), (r1*math.cos(p),r1*math.sin(p),z1),
                       (r1*math.cos(q),r1*math.sin(q),z1), (r0*math.cos(q),r0*math.sin(q),z0))
            triangle(a,c,b)
            triangle(a,d,c)
    housing = write_obj(positions, indices, normals, directory=directory)
    emitter = primitive("disk", radius=radius, segments=segments, directory=directory)
    # Use the actual polygonal area, not the analytic circle, for intensity.
    area = .5 * segments * radius**2 * math.sin(2*math.pi/segments)
    return emitter, housing, area
