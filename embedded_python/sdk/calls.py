"""The only place native exceptions become business codes.

``BridgeError`` passes through untouched (it already carries a code). Everything else a native
call raises is a failed operation, not a bad request: ``SERVICE_FAILED`` keeps the original text
in the message, which is read by humans and never parsed.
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
