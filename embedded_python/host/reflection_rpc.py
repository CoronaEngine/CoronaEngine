"""Editor-only reflection policy and per-connection weak object proxies."""
import enum
import inspect
import secrets
from typing import get_args

from errors import BridgeError
from host import native


# Names here grant capabilities. Signatures and mutability come from the live SDK.
FUNCTIONS = {
    "engine.scenes", "engine.create_scene", "scene.get",
    "scene.stop_sound", "scene.sound_count",
    "actor.set_foot_plant", "actor.clear_foot_plant",
}
PROPERTIES = {
    "Scene": {"id", "name", "enabled", "simulation_enabled", "actor_count", "actors"},
    "Actor": {"id", "guid", "name", "visible", "transform", "position", "rotation",
              "asset_state", "has_body", "mechanics", "move_state"},
}
METHODS = {
    "Scene": {"create_actor", "actor_by_id", "actor_by_guid", "play_sound", "destroy"},
    "Actor": {"move", "destroy"},
}
FACTORIES = {"ActorDesc": "actor_desc", "SoundDesc": "sound_desc", "MoveInput": "move_input"}
MAX_REFS = 2048
MAX_BATCH = 64


def invalid(message):
    raise BridgeError("INVALID_ARGUMENT", message)


def permitted(name, names):
    if not isinstance(name, str) or name not in names:
        raise BridgeError("PERMISSION_DENIED", "Member unavailable to the editor")


def describe_callable(fn):
    info = fn.__reflection__
    params = list(inspect.signature(fn).parameters.values())
    if info["kind"] == "method":
        params = params[1:]
    return {
        "parameters": [{"name": p.name, "type": t, "required": p.default is inspect.Parameter.empty}
                       for p, t in zip(params, info["parameter_types"])],
        "returnType": info["return_type"],
    }


def describe(sdk):
    bindings = sdk.__reflection__["functions"]
    types = {}
    structures, enums = {}, {}

    def collect(cls):
        for inner in get_args(cls):
            collect(inner)
        info = getattr(cls, "__reflection__", {})
        name = info.get("name")
        if info.get("kind") == "enum":
            enums[name] = [item.name.lower() for item in cls]
        if info.get("kind") == "structure" and name not in structures:
            structures[name] = {key: vars(cls)[key].__reflection__["type"] for key in cls.__annotations__}
            for field in cls.__annotations__.values():
                collect(field)

    def signature(fn):
        for annotation in fn.__annotations__.values():
            collect(annotation)
        return describe_callable(fn)

    for name, properties in PROPERTIES.items():
        cls = getattr(sdk, name)
        for key in properties.intersection(cls.__annotations__):
            collect(cls.__annotations__[key])
        types[name] = {
            "properties": {key: dict(vars(cls)[key].__reflection__)
                           for key in sorted(properties) if key in vars(cls)},
            "methods": {key: signature(vars(cls)[key])
                        for key in sorted(METHODS[name]) if key in vars(cls)},
        }
    return {"functions": {key: signature(bindings[key])
                          for key in sorted(FUNCTIONS) if key in bindings},
            "types": types, "structures": structures, "enums": enums}


def kind_of(obj):
    info = getattr(type(obj), "__reflection__", {})
    name = info.get("name")
    permitted(name, PROPERTIES)
    return name


def decode(value):
    if isinstance(value, dict):
        if "$int" in value:
            if set(value) != {"$int"} or not isinstance(value["$int"], str):
                invalid("Invalid integer")
            return int(value["$int"])
        return {k: decode(v) for k, v in value.items()}
    if isinstance(value, list):
        return [decode(v) for v in value]
    return value


class ReflectionSession:
    def __init__(self):
        self.objects = {}

    def close(self):
        self.objects.clear()

    def _target(self, sdk, target, resolved):
        if not isinstance(target, dict):
            invalid("Object required")
        if "$ref" in target:
            obj = self.objects.get(target["$ref"])
            if obj is None or target.get("$type") != kind_of(obj):
                raise BridgeError("CONTEXT_CHANGED", "Unknown or released reference")
            return obj
        # The selection model stores numeric scene/actor IDs across editor tabs.
        if set(target) not in ({"scene"}, {"scene", "actor"}) or any(
                type(v) is not int or v <= 0 for v in target.values()):
            invalid("Invalid selection")
        key = target["scene"], target.get("actor")
        if key in resolved:
            return resolved[key]
        scene = sdk.scene.get(target["scene"])
        if "actor" not in target:
            resolved[key] = scene
            return scene
        actor = scene.actor_by_id(target["actor"])
        if actor is None:
            raise BridgeError("CONTEXT_CHANGED", "Actor no longer belongs to this scene")
        resolved[key] = actor
        return actor

    def _get(self, obj, name):
        permitted(name, PROPERTIES[kind_of(obj)])
        return getattr(obj, name)

    def _encode(self, value, fields=None):
        if isinstance(value, list):
            return [self._encode(item, fields) for item in value]
        if value is None:
            return None
        if fields is not None:
            return {key: self._encode(self._get(value, key)) for key in fields}
        if isinstance(value, enum.Enum):
            return value.name.lower()
        if isinstance(value, int) and abs(value) > 2**53 - 1:
            return {"$int": str(value)}
        if isinstance(value, (bool, int, float, str)):
            return value
        if isinstance(value, dict):
            return {key: self._encode(item) for key, item in value.items()}
        info = getattr(type(value), "__reflection__", {})
        if info.get("kind") == "structure":
            from archive.live import reflected_value
            return self._encode(reflected_value(value))
        kind = kind_of(value)
        if len(self.objects) >= MAX_REFS:
            invalid("Release unused references or select fields")
        key = secrets.token_urlsafe(18)
        self.objects[key] = value
        return {"$ref": key, "$type": kind}

    def _invoke(self, sdk, obj, name, params):
        if obj is None:
            permitted(name, FUNCTIONS)
            fn = sdk.__reflection__["functions"][name]
        else:
            permitted(name, METHODS[kind_of(obj)])
            fn = getattr(obj, name)
        args, kwargs = params.get("args", []), params.get("kwargs", {})
        if not isinstance(args, list) or not isinstance(kwargs, dict):
            invalid("Expected positional and named arguments")
        bound = inspect.signature(fn).bind(*decode(args), **decode(kwargs))
        if params.get("fields") is not None:
            result = bound.signature.return_annotation
            while get_args(result):
                result = get_args(result)[0]
            kind = getattr(result, "__reflection__", {}).get("name")
            permitted(kind, PROPERTIES)
            for field in params["fields"]:
                permitted(field, PROPERTIES[kind])
        for key, item in bound.arguments.items():
            annotation = bound.signature.parameters[key].annotation
            type_name = getattr(annotation, "__reflection__", {}).get("name")
            if type_name in FACTORIES:
                from archive.live import sdk_descriptor
                if not isinstance(item, dict) or item.keys() - annotation.__annotations__.keys():
                    invalid("Invalid descriptor fields")
                instance = getattr(sdk, FACTORIES[type_name])()
                bound.arguments[key] = sdk_descriptor(sdk, instance, item)
        return fn(*bound.args, **bound.kwargs)

    def _single(self, sdk, op, params, resolved):
        if not isinstance(params, dict):
            invalid("Expected object parameters")
        name = params.get("name")
        fields = params.get("fields")
        if fields is not None and (not isinstance(fields, list) or len(fields) > MAX_BATCH
                                   or not all(isinstance(f, str) for f in fields)):
            invalid("Invalid field selection")
        target = params.get("target")
        obj = self._target(sdk, target, resolved) if target is not None else None
        if op == "invoke":
            resolved.clear()
            return self._encode(self._invoke(sdk, obj, name, params), fields)
        if obj is None:
            invalid("Missing target")
        if op == "release":
            del self.objects[target["$ref"]]
            return None
        if op == "get":
            return self._encode(self._get(obj, name), fields)
        if op == "set":
            permitted(name, PROPERTIES[kind_of(obj)])
            descriptor = vars(type(obj))[name]
            if not descriptor.__reflection__["writable"]:
                raise BridgeError("PERMISSION_DENIED", "Read-only property")
            value = decode(params["value"])
            if isinstance(value, (list, dict)):
                from archive.live import sdk_descriptor
                current = getattr(obj, name)
                if not getattr(type(current), "__reflection__", {}).get("kind") == "structure":
                    invalid("Expected scalar")
                if isinstance(value, dict) and value.keys() - type(current).__annotations__.keys():
                    invalid("Unknown field")
                value = sdk_descriptor(sdk, current, value)
            setattr(obj, name, value)
            return None
        invalid("Unknown reflection operation")

    def call(self, method, params):
        sdk = native.require()
        previous = set(self.objects)
        try:
            if method == "reflection.describe":
                return describe(sdk)
            if method == "reflection.batch":
                calls = params.get("calls")
                if not isinstance(calls, list) or len(calls) > MAX_BATCH:
                    invalid("Invalid batch size")
                # Ordered and fail-fast. Previous native writes remain committed.
                if any(not isinstance(item, dict) for item in calls):
                    invalid("Invalid batch item")
                resolved = {}
                return [self._single(sdk, item.get("op"), item, resolved) for item in calls]
            return self._single(sdk, method.removeprefix("reflection."), params, {})
        except Exception as exc:
            # The caller never received handles from a failed response.
            for key in self.objects.keys() - previous:
                del self.objects[key]
            if isinstance(exc, ReferenceError):
                raise BridgeError("CONTEXT_CHANGED", "Object expired") from exc
            if isinstance(exc, (TypeError, KeyError, ValueError, AttributeError)):
                raise BridgeError("INVALID_ARGUMENT", str(exc)) from exc
            raise
