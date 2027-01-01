"""Host mechanics: the entrypoints C++ resolves and the native boundary they need.

Nothing here owns a scene, a document or a service registry. ``host`` answers two questions:
when to start and stop (``bootstrap``, ``lifecycle``, ``loop``) and what the native module looks
like (``native``, ``logging``).
"""
