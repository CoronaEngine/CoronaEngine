"""Shared SDK view for graph compilation and MCP. Never cache live scene objects."""
from dataclasses import dataclass
from inspect import Parameter, signature
import keyword
from typing import Mapping


SCALARS = {"bool": bool, "string": str, "float": float, "double": float,
           **{f"{prefix}int{bits}": int for prefix in ("", "u") for bits in (8, 16, 32, 64)}}


@dataclass(frozen=True)
class Member:
    owner: str
    name: str
    reflection: Mapping
    metadata: Mapping
    parameters: tuple[Parameter, ...]
    doc: str

    @property
    def path(self):
        return f"{self.owner}.{self.name}"

    @property
    def kind(self):
        return self.reflection["kind"]

    @property
    def scalar_type(self):
        return SCALARS.get(self.reflection.get("type"))

    @property
    def command(self):
        return (self.kind == "method" and self.reflection.get("return_type") == "void"
                and not self.reflection.get("is_variadic")
                and len(self.parameters) == len(self.reflection["parameter_types"])
                and all(t in SCALARS for t in self.reflection["parameter_types"]))

    def exposed(self, surface):
        if surface == "mcp" and self.reflection.get("thread_bound"):
            return False
        return self.metadata.get(surface, self.metadata.get("editor", True))


class InterfaceRegistry:
    """One immutable-in-use snapshot per server build or graph compilation."""

    def __init__(self, sdk):
        self.has_reflection = hasattr(sdk, "__reflection__")
        self.functions = getattr(sdk, "__reflection__", {}).get("functions", {})
        self.members = {}
        for owner in ("Actor", "Camera", "Scene"):
            cls = getattr(sdk, owner, None)
            if cls is None:
                continue
            for name, binding in sorted(vars(cls).items()):
                info = getattr(binding, "__reflection__", {})
                if (info.get("owner") != owner or info.get("kind") not in ("method", "property")
                        or not name.isidentifier() or name.startswith("_") or keyword.iskeyword(name)):
                    continue
                params = ()
                if info["kind"] == "method":
                    params = tuple(signature(binding).parameters.values())[1:]
                member = Member(owner, name, info, getattr(binding, "__metadata__", {}),
                                params, binding.__doc__ or "")
                self.members[member.path] = member

    def exposed(self, surface):
        return (m for m in self.members.values() if m.exposed(surface))

    def has_function(self, name, surface):
        if name not in self.functions:
            return False
        fn = self.functions[name]
        if surface == "mcp" and getattr(fn, "__reflection__", {}).get("thread_bound"):
            return False
        metadata = getattr(fn, "__metadata__", {})
        return metadata.get(surface, metadata.get("editor", True))

    def project(self, surface, extensions, generate=None):
        """Merge Python extensions and reflected bindings, rejecting name collisions.

        Extensions yield (public name, optional SDK path, implementation).
        A custom method adapter replaces automatic generation for that path.
        A property adapter can coexist with a generated reader.
        """
        members = {m.path: m for m in self.exposed(surface)}
        entries = {}
        adapted = set()

        def add(name, value):
            if name in entries:
                raise ValueError(f"Duplicate {surface} entry {name}")
            entries[name] = value

        for name, path, value in extensions:
            if path:
                # Standalone MCP harnesses without a native registry can still
                # inspect adapter schemas. Calls require a live SDK as usual.
                if self.has_reflection and path not in members and not self.has_function(path, surface):
                    continue
                adapted.add(path)
            add(name, value)
        if generate is None:
            return entries
        for member in members.values():
            if member.kind == "method" and member.path in adapted:
                continue
            for name, value in generate(member):
                add(name, value)
        return entries
