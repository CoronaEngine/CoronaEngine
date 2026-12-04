"""Scene access: a thin wrapper over the dynamic functions the scene SDK registers.

Consumers import the submodule they need (``from sdk import scene``); this package re-exports
nothing, so a missing name never looks supported. Every function here is a name, an argument
order and a default - the bridge owns validation, defaults and the JSON shapes.
"""
