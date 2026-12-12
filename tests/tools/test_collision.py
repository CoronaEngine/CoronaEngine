import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import collision  # noqa: E402


BOX = {"min": [-1.0, -1.0, -1.0], "max": [1.0, 1.0, 1.0]}


def test_aabb_parsing_rejects_invalid_values():
    assert collision.aabb(BOX) == ((-1.0, -1.0, -1.0), (1.0, 1.0, 1.0))
    assert collision.aabb({"min": [0, 0], "max": [1, 1, 1]}) is None
    assert collision.aabb(None) is None


def test_point_and_sphere_queries():
    box = collision.aabb(BOX)
    assert collision.point_in_aabb((0.0, 0.0, 0.0), box)
    assert not collision.point_in_aabb((2.0, 0.0, 0.0), box)
    assert collision.sphere_aabb((2.0, 0.0, 0.0), 1.5, box)
    assert not collision.sphere_aabb((3.0, 0.0, 0.0), 1.0, box)


def test_ray_hits_the_nearest_slab():
    box = collision.aabb(BOX)
    assert collision.ray_aabb((0.0, 0.0, -5.0), (0.0, 0.0, 1.0), 10.0, box) == pytest.approx(4.0)
    assert collision.ray_aabb((5.0, 0.0, -5.0), (0.0, 0.0, 1.0), 10.0, box) is None
    assert collision.normalize((0.0, 0.0, 2.0)) == (0.0, 0.0, 1.0)


def test_circle_push_out():
    box = ((-1.0, -1.0, 0.0), (1.0, 1.0, 0.8))
    assert collision.push_out_circle((0.0, 0.0, 0.5), 0.3, box) == (0.0, 1.1)
    assert collision.push_out_circle((0.0, 0.0, 2.0), 0.3, box) is None
