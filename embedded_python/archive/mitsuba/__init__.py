"""Mitsuba scene import."""

import sys

# The packaged runtime ships an XML C accelerator (`_elementtree.pyd`) that faults inside
# importlib on this Windows build: the first XML import raised EXCEPTION_ACCESS_VIOLATION while
# the same file parses in under a second with the pure-Python implementation. Blocking the
# accelerator here covers every submodule, because importing one imports this package first.
sys.modules.setdefault("_elementtree", None)

from .parser import read_scene  # noqa: E402  (must follow the accelerator guard)

__all__ = ["read_scene"]
