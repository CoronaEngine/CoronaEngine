"""Small CPU collision helpers over the bridge's AABB snapshots."""
from __future__ import annotations

import math


def aabb(value):
    """Normalize ``{"min": [...], "max": [...]}`` into ``(min, max)`` or ``None``."""
    if not isinstance(value, dict):
        return None
    low = value.get("min")
    high = value.get("max")
    if not isinstance(low, (list, tuple)) or not isinstance(high, (list, tuple)):
        return None
    if len(low) < 3 or len(high) < 3:
        return None
    try:
        low = tuple(float(v) for v in low[:3])
        high = tuple(float(v) for v in high[:3])
    except (TypeError, ValueError):
        return None
    if any(not math.isfinite(v) for v in low + high):
        return None
    return (low, high)


def point_in_aabb(point, box):
    if box is None:
        return False
    low, high = box
    return all(low[i] <= point[i] <= high[i] for i in range(3))


def sphere_aabb(center, radius, box):
    if box is None:
        return False
    low, high = box
    dx = max(low[0] - center[0], 0.0, center[0] - high[0])
    dy = max(low[1] - center[1], 0.0, center[1] - high[1])
    dz = max(low[2] - center[2], 0.0, center[2] - high[2])
    return dx * dx + dy * dy + dz * dz <= radius * radius


def ray_aabb(origin, direction, max_distance, box):
    """Slab test; returns the entry distance or ``None``."""
    if box is None:
        return None
    low, high = box
    t_min = 0.0
    t_max = max_distance
    for i in range(3):
        d = direction[i]
        if abs(d) < 1e-9:
            if origin[i] < low[i] or origin[i] > high[i]:
                return None
            continue
        inv = 1.0 / d
        t1 = (low[i] - origin[i]) * inv
        t2 = (high[i] - origin[i]) * inv
        if t1 > t2:
            t1, t2 = t2, t1
        t_min = max(t_min, t1)
        t_max = min(t_max, t2)
        if t_min > t_max:
            return None
    return t_min


def normalize(direction):
    length = math.sqrt(sum(v * v for v in direction))
    if length <= 1e-9:
        return None
    return tuple(v / length for v in direction)


def push_out_circle(point, radius, box):
    """Push a circle in the XZ plane out of an AABB.

    Returns ``(x, z)`` when a push is needed, otherwise ``None``.
    """
    if box is None:
        return None
    low, high = box
    cx, cz = point[0], point[2]
    closest_x = min(max(cx, low[0]), high[0])
    closest_z = min(max(cz, low[2]), high[2])
    dx = cx - closest_x
    dz = cz - closest_z
    distance_sq = dx * dx + dz * dz
    if distance_sq >= radius * radius:
        return None
    if distance_sq > 1e-12:
        distance = math.sqrt(distance_sq)
        return (cx + dx / distance * (radius - distance),
                cz + dz / distance * (radius - distance))
    # The center is inside the box: exit along the shallowest axis.
    left = cx - low[0]
    right = high[0] - cx
    back = cz - low[2]
    front = high[2] - cz
    smallest = min(left, right, back, front)
    if smallest == left:
        return (low[0] - radius, cz)
    if smallest == right:
        return (high[0] + radius, cz)
    if smallest == back:
        return (cx, low[2] - radius)
    return (cx, high[2] + radius)
