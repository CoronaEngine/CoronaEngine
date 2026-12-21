"""The one native boundary: module loading, dynamic calls and the host stop flag.

``dynamic_call`` reads the same process-wide registry the CEF layer reads, so a function added
to ``src/host/scene_bridge`` is reachable from Python without a second binding list. Nothing here
caches that registry, retries a call, or invents a schema.

A missing module is not an import error: ``main`` must stay importable on a machine without the
engine. It becomes a typed refusal at the point of use.
"""

from importlib import import_module

from errors import BridgeError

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


def call(name, *args):
    """Invoke a registered dynamic function; native errors propagate unchanged."""
    module = require()
    dynamic_call = getattr(module, "dynamic_call", None)
    if not callable(dynamic_call):
        raise BridgeError(
            "NATIVE_UNAVAILABLE",
            "the CoronaEngine module has no dynamic_call; the scene SDK bridge is not installed")
    return dynamic_call(name, *args)


def functions():
    """Names in the dynamic registry right now; never cached, ``install()`` can change it."""
    module = require()
    available = getattr(module, "dynamic_functions", None)
    if not callable(available):
        raise BridgeError(
            "NATIVE_UNAVAILABLE",
            "the CoronaEngine module has no dynamic_functions; the scene SDK bridge is not installed")
    return list(available())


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


def signal_take():
    """The next editor signal as ``(id, name, payload)``, or ``None``.

    A host without the binding and a mailbox with nothing queued answer the same thing, so the
    loop needs no special case for "the engine is not there".
    """
    module = load()
    take = getattr(module, "signal_take", None) if module is not None else None
    if not callable(take):
        return None
    return take()


def signal_settle(request_id, ok, payload_json=""):
    """Hand one editor signal's result back; False when the binding is missing."""
    module = load()
    settle = getattr(module, "signal_settle", None) if module is not None else None
    if not callable(settle):
        return False
    settle(int(request_id), bool(ok), payload_json or "")
    return True
