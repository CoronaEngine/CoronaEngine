"""Build Python declarations from a snapshot of the host reflection table."""

import enum
import inspect
import keyword
from types import SimpleNamespace


def _identifier(name):
    return name.isidentifier() and not name.startswith("__") and not keyword.iskeyword(name)


class _Proxy:
    __slots__ = ("_native",)

    def __new__(cls):
        raise TypeError(f"{cls.__name__} must be returned by a reflected function")


def _build(module, types, functions, previous, previous_classes):
    names = {t["id"]: t["name"] for t in types}
    classes = {}
    exports = {}
    builtin = {"void": None, "bool": bool, "string": str, "float": float,
               "double": float, "any": object, "object": object, "data": object}
    builtin.update({prefix + str(n): int for prefix in ("int", "uint") for n in (8, 16, 32, 64)})

    def publish(name, value):
        parts = name.split(".")
        # Preserve getattr access to existing names such as texture.import.
        if not all(part.isidentifier() and not part.startswith("__") for part in parts):
            return
        root = parts[0]
        if root in vars(module) and vars(module)[root] is not previous.get(root, _missing):
            return  # Host-support functions and user attributes have priority.
        scope = exports
        for part in parts[:-1]:
            group = scope.setdefault(part, SimpleNamespace())
            if not isinstance(group, SimpleNamespace):
                return
            scope = vars(group)
        scope.setdefault(parts[-1], value)

    def integer(t, bits):
        if names[t["underlying"]].startswith("int") and bits >= 1 << 63:
            return bits - (1 << 64)
        return bits

    for t in types:
        name = t["name"]
        leaf = name.split(".")[-1]
        if t["kind"] == "builtin":
            classes[t["id"]] = builtin.get(name, object)
            continue
        # Descriptors are immutable for the lifetime of their registration.
        # Reusing by ID keeps isinstance and enum singleton comparisons valid.
        if t["id"] in previous_classes:
            cls = previous_classes[t["id"]]
        elif t["kind"] == "enum":
            entries = {k: integer(t, v[2]) for k, v in t["values"].items()}
            cls = enum.Enum(leaf, entries, module=module.__name__, qualname=name)
            for k, v in t["values"].items():
                cls[k]._native = v[1]
        else:
            cls = type(leaf, (_Proxy,), {"__slots__": (), "__module__": module.__name__,
                                         "__qualname__": name})
        classes[t["id"]] = cls
        publish(name, cls)

    def unpack(raw):
        # Only native handles are encoded as tuples. ABI lists arrive as lists.
        if not isinstance(raw, tuple):
            return raw
        type_id, capsule, bits = raw
        cls = classes[type_id]
        if issubclass(cls, enum.Enum):
            return cls(integer(by_id[type_id], bits))
        instance = object.__new__(cls)
        instance._native = capsule
        return instance

    def metadata(items):
        return {key: unpack(value) for key, value in items.items()}

    def function(info, method=False):
        params = []
        if method:
            params.append(inspect.Parameter("self", inspect.Parameter.POSITIONAL_ONLY))
        used = {p.name for p in params}
        optional = False
        kind = inspect.Parameter.POSITIONAL_OR_KEYWORD
        for i, (name, type_id, required, default) in enumerate(info["params"]):
            if not _identifier(name) or name in used:
                name = f"arg{i}"
                while name in used:
                    name += "_"
            used.add(name)
            # The ABI permits defaults before required parameters. Python needs
            # a keyword-only suffix in that case to keep a valid signature.
            if required and optional:
                kind = inspect.Parameter.KEYWORD_ONLY
            optional = optional or not required
            params.append(inspect.Parameter(name, kind,
                          default=inspect.Parameter.empty if required else unpack(default),
                          annotation=classes[type_id]))
        if info["variadic"]:
            tail = "args"
            while tail in used:
                tail += "_"
            pos = next((i for i, p in enumerate(params) if p.kind == p.KEYWORD_ONLY), len(params))
            params.insert(pos, inspect.Parameter(tail, inspect.Parameter.VAR_POSITIONAL))
        signature = inspect.Signature(params, return_annotation=classes[info["return"]])
        leaf = info["name"].split(".")[-1]

        def invoke(*args, **kwargs):
            bound = signature.bind(*args, **kwargs).arguments
            values = [bound.get(p.name) for p in params if p.kind != p.VAR_POSITIONAL]
            if info["variadic"]:
                values.extend(bound.get(tail, ()))
            if method:
                return unpack(info["invoke"](values[0]._native, tuple(values[1:])))
            return unpack(info["invoke"](None, tuple(values)))

        invoke.__name__ = leaf
        invoke.__qualname__ = info["name"]
        invoke.__module__ = module.__name__
        invoke.__signature__ = signature
        invoke.__annotations__ = {p.name: p.annotation for p in params if p.annotation is not p.empty}
        invoke.__annotations__["return"] = signature.return_annotation
        invoke.__metadata__ = metadata(info["metadata"])
        invoke.__doc__ = invoke.__metadata__.get("doc")
        return invoke

    def member(name, type_id, writable, annotations, access):
        def read(self):
            return unpack(access(self._native, ()))

        def write(self, value):
            replacement = access(self._native, (value,))
            if replacement is not None:  # Structures have copy-on-write semantics.
                self._native = replacement[1]

        read.__annotations__ = {"return": classes[type_id]}
        read.__metadata__ = metadata(annotations)
        return property(read, write if writable else None, doc=read.__metadata__.get("doc"))

    by_id = {t["id"]: t for t in types}
    for t in types:
        if t["kind"] == "builtin":
            continue
        cls = classes[t["id"]]
        cls.__metadata__ = metadata(t["metadata"])
        for item in t["members"]:
            if _identifier(item[0]) and item[0] != "_native":
                setattr(cls, item[0], member(*item))
        for method in t["methods"]:
            leaf = method["name"].split(".")[-1]
            if _identifier(leaf) and leaf != "_native":
                setattr(cls, leaf, function(method, True))
    for info in functions:
        publish(info["name"], function(info))
    for name, value in previous.items():
        if name not in exports and vars(module).get(name) is value:
            delattr(module, name)
    vars(module).update(exports)
    return exports, unpack, classes


_missing = object()
