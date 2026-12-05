"""The only place native exceptions become business codes.

``call`` / ``available`` reach the process-wide dynamic registry from Python. Editor scripts use
the namespaces the native module generates (``CoronaEngine.scene.create(...)``); this module is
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
