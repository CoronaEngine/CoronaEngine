"""Build Python declarations from a snapshot of the host reflection table."""

import enum
import inspect
import keyword
from types import MappingProxyType, SimpleNamespace


def _identifier(name):
    return name.isidentifier() and not name.startswith("__") and not keyword.iskeyword(name)


class _Member(property):
    """A reflected field or property, inspectable without reading an instance."""


class _Proxy:
    __slots__ = ("_native",)

    def __new__(cls, *args, **kwargs):
        if "__factory__" in vars(cls):
            return cls.__factory__(*args, **kwargs)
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
            return  # Runtime context and user attributes have priority.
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

    containers = {"list", "map", "optional"}
    for t in types:
        if t["kind"] in containers:
            continue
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
        cls.__reflection_id__ = t["id"]
        cls.__reflection__ = MappingProxyType({
            "name": name, "kind": t["kind"],
            "underlying_type": names[t["underlying"]] if t["kind"] == "enum" else None,
        })
        classes[t["id"]] = cls
        publish(name, cls)

    # Resolve wrappers after declaring all nominal types. Snapshot order does
    # not imply dependency order, and a struct may contain a list of itself.
    by_id = {t["id"]: t for t in types}

    def annotation(type_id):
        if type_id not in classes:
            t = by_id[type_id]
            child = annotation(t["underlying"])
            if t["kind"] == "list":
                classes[type_id] = list[child]
            elif t["kind"] == "map":
                classes[type_id] = dict[str, child]
            else:
                classes[type_id] = child | None
        return classes[type_id]

    for t in types:
        annotation(t["id"])

    def unpack(raw):
        if isinstance(raw, list):
            return [unpack(item) for item in raw]
        if isinstance(raw, dict):
            return {key: unpack(item) for key, item in raw.items()}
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

    def function(info):
        owner = names.get(info["owner"])
        method = owner is not None
        binary_parameter = info["metadata"].get("bytes_parameter", "")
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
            binary = binary_parameter == name
            value = inspect.Parameter.empty if required else unpack(default)
            if binary and not required:
                value = value.encode()
            params.append(inspect.Parameter(name, kind, default=value,
                                            annotation=bytes if binary else classes[type_id]))
        fixed = params[int(method):]
        native = info["bind"]([p.name for p in fixed],
                              sum(p.kind != p.KEYWORD_ONLY for p in fixed), binary_parameter)
        if info["variadic"]:
            tail = "args"
            while tail in used:
                tail += "_"
            pos = next((i for i, p in enumerate(params) if p.kind == p.KEYWORD_ONLY), len(params))
            params.insert(pos, inspect.Parameter(tail, inspect.Parameter.VAR_POSITIONAL))
        signature = inspect.Signature(params, return_annotation=classes[info["return"]])
        leaf = info["name"].split(".")[-1]

        def invoke(*args, **kwargs):
            if method:
                if not args:
                    raise TypeError("missing positional argument: self")
                return unpack(native(args[0]._native, args[1:], kwargs))
            return unpack(native(None, args, kwargs))

        invoke.__name__ = leaf
        invoke.__qualname__ = info["name"]
        invoke.__module__ = module.__name__
        invoke.__reflection_id__ = info["id"]
        # Python annotations alone lose distinctions such as int64 vs uint64.
        invoke.__reflection__ = MappingProxyType({
            "name": info["name"], "kind": "method" if method else "function", "owner": owner,
            "parameter_types": tuple(names[p[1]] for p in info["params"]),
            "return_type": names[info["return"]], "is_variadic": info["variadic"],
            "is_const": info["is_const"], "thread_bound": info["thread_bound"],
        })
        invoke.__signature__ = signature
        invoke.__annotations__ = {p.name: p.annotation for p in params if p.annotation is not p.empty}
        invoke.__annotations__["return"] = signature.return_annotation
        invoke.__metadata__ = metadata(info["metadata"])
        invoke.__doc__ = invoke.__metadata__.get("doc")
        return invoke

    def member(name, kind, owner_id, type_id, writable, annotations, access):
        def read(self):
            return unpack(access(self._native, ()))

        def write(self, value):
            replacement = access(self._native, (value,))
            if replacement is not None:  # Structures have copy-on-write semantics.
                self._native = replacement[1]

        read.__annotations__ = {"return": classes[type_id]}
        write.__annotations__ = {"value": classes[type_id], "return": None}
        read.__metadata__ = metadata(annotations)
        read.__doc__ = read.__metadata__.get("doc")
        descriptor = _Member(read, write if writable else None)
        descriptor.__metadata__ = read.__metadata__
        descriptor.__reflection__ = MappingProxyType({
            "name": name, "kind": kind, "owner": names[owner_id],
            "type": names[type_id], "writable": writable,
        })
        return descriptor

    for t in types:
        if t["kind"] == "builtin" or t["kind"] in containers:
            continue
        cls = classes[t["id"]]
        cls.__metadata__ = metadata(t["metadata"])
        cls.__annotations__ = {}
        for item in t["members"]:
            if _identifier(item[0]) and item[0] != "_native":
                descriptor = member(*item)
                setattr(cls, item[0], descriptor)
                cls.__annotations__[item[0]] = descriptor.fget.__annotations__["return"]
        for method in t["methods"]:
            leaf = method["name"].split(".")[-1]
            if _identifier(leaf) and leaf != "_native":
                setattr(cls, leaf, function(method))
    def record_constructor(cls, prototype):
        # Writes replace the native handle. Instances can share the immutable
        # prototype until their first edit, including nested collection fields.
        fields = [inspect.Parameter(name, inspect.Parameter.KEYWORD_ONLY,
                                    default=Ellipsis, annotation=annotation)
                  for name, annotation in cls.__annotations__.items()
                  if getattr(cls, name).fset is not None]
        signature = inspect.Signature(fields, return_annotation=cls)

        def construct(**kwargs):
            signature.bind(**kwargs)
            instance = object.__new__(cls)
            instance._native = prototype._native
            for name, value in kwargs.items():
                setattr(instance, name, value)
            return instance

        construct.__signature__ = signature
        return construct

    # The flat index and dotted namespaces share exactly the same callables.
    # Keep non-identifier names available to string-based tools as well.
    bindings = {info["name"]: function(info) for info in functions}
    for t in types:
        if t["kind"] not in ("structure", "object"):
            continue
        cls = classes[t["id"]]
        factory = bindings.get(cls.__metadata__.get("constructor"))
        prototype = cls.__metadata__.pop("prototype", None)
        if type(prototype) is cls:
            factory = record_constructor(cls, prototype)
        if factory is not None and factory.__signature__.return_annotation is cls:
            cls.__factory__ = staticmethod(factory)
            cls.__signature__ = factory.__signature__
        elif "__factory__" in vars(cls):
            del cls.__factory__, cls.__signature__
    for name, binding in bindings.items():
        publish(name, binding)
    # An alias points to the same callable. It never duplicates a registry entry
    # or shadows a canonical name.
    for binding in bindings.values():
        alias = binding.__metadata__.get("legacy_alias")
        if alias:
            publish(alias, binding)
    for name, value in previous.items():
        if name not in exports and vars(module).get(name) is value:
            delattr(module, name)
    vars(module).update(exports)
    nominal = {t["name"]: classes[t["id"]] for t in types if t["kind"] in ("object", "structure", "enum")}
    module.__reflection__ = MappingProxyType({"functions": MappingProxyType(bindings),
                                             "types": MappingProxyType(nominal)})
    return exports, classes


_missing = object()
