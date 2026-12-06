"""Names the shell may ask the runtime to handle.

The transport (one C++ mailbox, phase two) carries an opaque name; this module decides what a
name means. An unknown name is a caller bug, not a quiet no-op.
"""
from __future__ import annotations

from errors import BridgeError

_handlers = {}


def register(name, handler):
    if not name or not callable(handler):
        raise ValueError("A signal needs a name and a callable handler")
    _handlers[name] = handler


def names():
    """Every registered signal, sorted."""
    return sorted(_handlers)


def dispatch(name, payload=None):
    """Run the handler for `name` and return its result."""
    handler = _handlers.get(name)
    if handler is None:
        raise BridgeError("INVALID_ARGUMENT", f"Unknown signal: {name}")
    return handler(payload or {})
