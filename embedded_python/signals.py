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


def failure_payload(error):
    """The settled JSON for a refused signal: code, message, and optional details.

    ``details`` carries what a caller can act on without parsing prose (the line of a
    syntax error, the field that failed); it stays out of the payload when empty.
    """
    payload = {"code": getattr(error, "code", "SERVICE_FAILED"), "message": str(error)}
    details = getattr(error, "details", None)
    if details:
        payload["details"] = details
    return payload
