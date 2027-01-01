"""Homogeneous media and their explicit interfaces, independent of surface actors."""

import json
import math
import struct
from pathlib import Path

from .errors import ArchiveParseError
from . import transforms as tr


FLOAT_MAX = 3.4028234663852886e38


def _float32(value):
    return struct.unpack("=f", struct.pack("=f", value))[0]


def empty_media():
    return {"schema": 1, "mediums": [], "boundaries": []}


def _number(value, name, *, minimum=0.):
    if (type(value) not in (int, float) or not math.isfinite(value)
            or value < minimum or abs(value) > FLOAT_MAX):
        raise ValueError(f"Medium {name} must be a finite renderer number >= {minimum}")
    return value


def _rgb(value, name):
    if not isinstance(value, list) or len(value) != 3:
        raise ValueError(f"Medium {name} requires three coefficients")
    return [_number(x, name) for x in value]


def _identifier(value):
    if not isinstance(value, str) or not value or "\0" in value:
        raise ValueError("Medium and boundary ids must be nonempty strings")
    return value


def _interface(interface, ids):
    if not isinstance(interface, dict) or set(interface) != {"inside", "outside"}:
        raise ValueError("Medium interface requires inside and outside")
    for side in ("inside", "outside"):
        ref = interface[side]
        if ref is not None and _identifier(ref) not in ids:
            raise ValueError(f"Unknown medium reference: {ref}")


def validate_media(media, actors=()):
    """Validate untrusted snapshots and saves without applying the density scale."""
    try:
        if (not isinstance(media, dict) or set(media) != {"schema", "mediums", "boundaries"}
                or type(media["schema"]) is not int or media["schema"] != 1):
            raise ValueError("Expected scene.media schema 1")
        for name in ("mediums", "boundaries"):
            if not isinstance(media[name], list) or len(media[name]) > 100_000:
                raise ValueError(f"Expected at most 100000 media {name}")
        ids = set()
        for medium in media["mediums"]:
            if not isinstance(medium, dict) or set(medium) != {"id", "type", "sigma_a", "sigma_s", "scale", "g"}:
                raise ValueError("Invalid homogeneous medium fields")
            key = _identifier(medium["id"])
            if key in ids:
                raise ValueError(f"Duplicate medium id: {key}")
            ids.add(key)
            if medium["type"] != "homogeneous":
                raise ArchiveParseError("MEDIUM_UNSUPPORTED", f"Unsupported medium type: {medium['type']}")
            _rgb(medium["sigma_a"], "sigma_a")
            _rgb(medium["sigma_s"], "sigma_s")
            _number(medium["scale"], "scale")
            for name in ("sigma_a", "sigma_s"):
                for coefficient in medium[name]:
                    _number(coefficient * medium["scale"], "scaled " + name)
            scale = _float32(medium["scale"])
            for absorption, scattering in zip(medium["sigma_a"], medium["sigma_s"]):
                # Match the renderer's float addition and density scale.
                extinction = _float32(_float32(absorption) + _float32(scattering))
                _number(_float32(extinction * scale), "scaled extinction")
            g = _float32(_number(medium["g"], "g", minimum=-1.))
            if not -1 < g < 1:
                raise ValueError("Medium g must be strictly between -1 and 1")
        boundary_ids = set()
        for boundary in media["boundaries"]:
            # Keep existing Mitsuba cube archives readable while PBRT supplies
            # an indexed mesh. This is input compatibility, not shape traversal.
            legacy_cube = isinstance(boundary, dict) and "mesh" not in boundary
            required = {"id", "shape" if legacy_cube else "mesh", "object_to_world", "inside", "outside"}
            optional = set() if legacy_cube else {"flip_normals"}
            if (not isinstance(boundary, dict) or not required <= boundary.keys()
                    or boundary.keys() - required - optional):
                raise ValueError("Invalid medium boundary fields")
            key = _identifier(boundary["id"])
            if key in boundary_ids:
                raise ValueError(f"Duplicate medium boundary id: {key}")
            boundary_ids.add(key)
            if legacy_cube:
                if boundary["shape"] != "cube":
                    raise ValueError(f"Unsupported legacy medium boundary shape: {boundary['shape']}")
            else:
                mesh = boundary["mesh"]
                if (not isinstance(mesh, str) or "\0" in mesh or not Path(mesh).is_absolute()
                        or Path(mesh).suffix.lower() not in {".obj", ".ply"}):
                    raise ValueError("Medium boundary mesh requires an absolute OBJ or PLY path")
            if type(boundary.get("flip_normals", False)) is not bool:
                raise ValueError("Medium boundary flip_normals must be boolean")
            matrix = boundary["object_to_world"]
            if not isinstance(matrix, list) or any(type(x) not in (int, float) for x in matrix):
                raise ValueError("Expected a numeric boundary transform")
            tr.inverse(tr.affine(matrix))
            _interface({k: boundary[k] for k in ("inside", "outside")}, ids)
        for actor in actors:
            if "medium_interface" in actor:
                _interface(actor["medium_interface"], ids)
        return media
    except ArchiveParseError:
        raise
    except (KeyError, TypeError, ValueError, OverflowError) as exc:
        raise ArchiveParseError("INVALID_MEDIA", str(exc)) from exc


def media_from_sections(sections):
    """Read the portable [media] JSON and validate every saved actor reference."""
    try:
        media = json.loads(sections["media"]["data"]) if "media" in sections else empty_media()
        actors = [{"medium_interface": json.loads(value)}
                  for key, value in sections.get("actors", {}).items() if key.endswith(".medium_interface")]
    except (KeyError, TypeError, ValueError) as exc:
        raise ArchiveParseError("INVALID_MEDIA", f"Invalid media JSON: {exc}") from exc
    return validate_media(media, actors)
