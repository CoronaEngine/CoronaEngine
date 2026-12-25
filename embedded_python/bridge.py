"""The only place native exceptions become business codes.

``call`` / ``available`` use the generated reflection bindings. Editor scripts use
the namespaces the native module generates (``CoronaEngine.engine.create_scene(...)``); this module is
for Python code that wants the coded ``BridgeError`` instead of the raw native exception.
"""

from errors import BridgeError
from host import native


def call(name, *args):
    """Invoke one registered dynamic function."""
    try:
        return native.call(name, *args)
    except BridgeError:
        raise
    except Exception as error:
        raise BridgeError("SERVICE_FAILED", f"{name} failed: {error}") from error


def available():
    """Names the SDK bridge has registered right now."""
    return native.functions()
