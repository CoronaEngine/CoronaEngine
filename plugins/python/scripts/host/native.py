"""Native module loading, generated reflection bindings and host controls.

A missing module is not an import error: ``main`` must stay importable on a machine without the
engine. It becomes a typed refusal at the point of use.
"""

from importlib import import_module

from shared.errors import BridgeError

# A marker has to be a name the module actually binds. ``send_log`` is host support, so it
# survives engine generations that come and go above it.
LOADER_MARKERS = ("send_log",)

_module = None
_loaded = False
_stop_warning_logged = False


def logger():
    import logging

    return logging.getLogger(__name__)


def load():
    """Import the native module once; returns None when there is none."""
    global _module, _loaded
    if not _loaded:
        _loaded = True
        try:
            module = import_module("CoronaEngine")
        except Exception:
            module = None
        if module is not None and not any(
                hasattr(module, marker) for marker in LOADER_MARKERS):
            module = None
        _module = module
    return _module


def install(module):
    """Bind a module directly; tests use this instead of a real interpreter."""
    global _module, _loaded, _stop_warning_logged
    _module = module
    _loaded = True
    _stop_warning_logged = False


def reset():
    """Forget the loaded module and the once-only warnings."""
    global _module, _loaded, _stop_warning_logged
    _module = None
    _loaded = False
    _stop_warning_logged = False


def require():
    module = load()
    if module is None:
        raise BridgeError("NATIVE_UNAVAILABLE", "the CoronaEngine module is unavailable")
    return module


def read_consistent(project):
    """Run a side-effect-free projection, retrying if its input version changes."""
    return require()._reflection["read_consistent"](project)


def should_stop():
    """True once the host asked the loop to stop; a missing binding refuses, once."""
    global _stop_warning_logged
    module = load()
    stop = getattr(module, "should_stop", None) if module is not None else None
    if not callable(stop):
        if not _stop_warning_logged:
            _stop_warning_logged = True
            logger().error("event=host.binding.unavailable binding=should_stop")
        raise BridgeError("NATIVE_UNAVAILABLE", "the host stop flag is not bound (should_stop)")
    return bool(stop())
