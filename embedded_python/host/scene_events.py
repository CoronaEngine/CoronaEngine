"""Scene callbacks are registered and delivered on the Python runtime thread."""
import logging

from host import native

_listeners = {}


def subscribe(scene, callback):
    """Return an idempotent unsubscribe function for this registration only."""
    if not callable(callback):
        raise TypeError("Expected a scene change callback")
    api = native.require().scene
    token = api.subscribe_changes(scene)
    _listeners[token] = callback

    def unsubscribe():
        if _listeners.pop(token, None) is not None:
            api.unsubscribe_changes(token)

    return unsubscribe


def dispatch():
    if not _listeners:
        return
    api = native.require().scene
    for token, callback in tuple(_listeners.items()):
        if token not in _listeners:
            continue
        batch = api.take_changes(token)
        if not batch.reset_required and not batch.events:
            continue
        closed = any(event.kind == "SceneReset" for event in batch.events)
        try:
            callback(batch)
        except Exception:
            logging.getLogger(__name__).exception("Scene change listener failed")
        finally:
            if closed and _listeners.pop(token, None) is not None:
                api.unsubscribe_changes(token)


def clear():
    for token in tuple(_listeners):
        native.require().scene.unsubscribe_changes(token)
        _listeners.pop(token, None)
