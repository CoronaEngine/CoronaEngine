"""Mitsuba scene import."""

import sys

sys.modules.setdefault("_elementtree", None)

from .parser import read_scene  # noqa: E402  (must follow the accelerator guard)

__all__ = ["read_scene"]
