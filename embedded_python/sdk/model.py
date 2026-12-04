"""Model import functions (``model.*``).

Importing is asynchronous: the handle comes back immediately and ``state`` moves
queued -> loading -> ready/failed. The resource stays pinned until ``release``.
"""

from .calls import call


def import_model(scene, path, desc=None):
    return call("model.import", scene, path, {} if desc is None else desc)


def state(scene, model):
    return call("model.state", scene, model)


def release(scene, model):
    call("model.release", scene, model)
