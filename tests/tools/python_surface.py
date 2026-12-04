"""Reference lists for the Python-face rules.

- ``ABSENT_MODULE_NAMES`` - names the object-model deletion removed; binding one again is a
  mistake, not a decision.
- ``BINDING_GROUPS`` - the group installers the module must call, in this order.
- ``SDK_PREFIXES`` - the dynamic-function namespaces the ``sdk`` package may call.
"""

# Group installers, in the order the module calls them: host support first, the dynamic
# registry second. There is no CEF transport group any more.
BINDING_GROUPS = ("BindHostSupport", "install_dynamic_bindings")

# The only namespaces a Python wrapper may call into. The scene SDK registers exactly these.
SDK_PREFIXES = ("scene.", "actor.", "camera.", "model.")

# The object model deleted with the script runtime; binding any of these again needs a decision.
ABSENT_MODULE_NAMES = frozenset({
    "BindEngineObjectModel",
    "camera_follow_set_input_enabled",
    "Acoustics",
    "Actor",
    "ActorProfile",
    "Camera",
    "Environment",
    "Geometry",
    "Mechanics",
    "Optics",
    "Scene",
})
