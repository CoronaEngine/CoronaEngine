"""Exercise only the installed C ABI, including descriptor and result lifetimes."""

from contextlib import ExitStack
import os
from pathlib import Path
import sys

# A relocated interpreter may need its original runtime for _ctypes.
with ExitStack() as deps:
    if hasattr(os, "add_dll_directory"):
        home = Path(sys.base_prefix)
        for folder in (home, home / "Library/bin"):
            if folder.is_dir():
                deps.enter_context(os.add_dll_directory(str(folder)))
    import ctypes as c

U32, U64, Size, Ptr = c.c_uint32, c.c_uint64, c.c_size_t, c.c_void_p
Header = U32 * 2
Id = U64 * 2


class Value(c.Structure):
    _fields_ = [
        ("type", U32), ("reserved", U32), ("bits", U64),
        ("text", c.c_char_p), ("text_size", Size), ("type_id", Id),
        ("handle", U64), ("items", Ptr), ("keys", Ptr), ("count", Size),
    ]


class Result(c.Structure):
    _fields_ = [("value", Value), ("error", c.c_char_p)]


class Function(c.Structure):
    pass


ResultPtr = c.POINTER(Result)
Invoke = c.CFUNCTYPE(U32, c.POINTER(Function), U64, c.POINTER(Value), Size, c.POINTER(ResultPtr))
Function._fields_ = [
    ("name", c.c_char_p), ("id", Id), ("owner", Id), ("return_type", Id),
    ("parameters", Ptr), ("parameter_count", Size), ("metadata", Ptr),
    ("metadata_count", Size), ("variadic", U32), ("const", U32),
    ("thread_bound", U32), ("invoke", Invoke),
]


class Snapshot(c.Structure):
    _fields_ = [
        ("functions", c.POINTER(Function)), ("function_count", Size),
        ("types", Ptr), ("type_count", Size),
    ]


View = c.POINTER(Snapshot)


class Reflection(c.Structure):
    _fields_ = [
        ("header", Header),
        ("acquire", c.CFUNCTYPE(U32, c.POINTER(View))),
        ("release_snapshot", c.CFUNCTYPE(None, View)),
        ("release_result", c.CFUNCTYPE(None, ResultPtr)),
        ("retain", Ptr), ("release", Ptr),
    ]


class EngineDesc(c.Structure):
    _fields_ = [("header", Header), ("systems", U32), ("tick_rate", U32)]


class Engine(c.Structure):
    _fields_ = [
        ("header", Header), ("reflection", c.POINTER(Reflection)),
        ("status_string", Ptr), ("last_error", c.CFUNCTYPE(c.c_char_p)),
        ("defaults", c.CFUNCTYPE(None, c.POINTER(EngineDesc), Size)),
        ("initialize", c.CFUNCTYPE(U32, c.POINTER(EngineDesc))),
        ("shutdown", c.CFUNCTYPE(U32)), ("initialized", Ptr),
        ("tick", c.CFUNCTYPE(U32, c.c_double)), ("flush", Ptr),
        ("request_exit", c.CFUNCTYPE(None)), ("should_exit", Ptr),
    ]


def exercise(lib):
    lib.get_engine_api.argtypes = [U32]
    lib.get_engine_api.restype = c.POINTER(Engine)
    if lib.get_engine_api(3) or not lib.get_engine_api(4):
        raise RuntimeError("version negotiation failed")
    engine = lib.get_engine_api(4).contents
    if tuple(engine.header) != (c.sizeof(Engine), 4):
        raise RuntimeError("invalid engine table")
    api = engine.reflection.contents
    if tuple(api.header) != (c.sizeof(Reflection), 4):
        raise RuntimeError("invalid reflection table")

    desc = EngineDesc()
    engine.defaults(c.byref(desc), c.sizeof(desc))
    desc.systems = 3
    if engine.initialize(c.byref(desc)):
        raise RuntimeError(engine.last_error())
    view = View()
    try:
        if api.acquire(c.byref(view)):
            raise RuntimeError("snapshot unavailable")
        functions = {f.name: f for f in view.contents.functions[:view.contents.function_count]}

        def call(name, *args):
            f = functions[name]
            result = ResultPtr()
            try:
                if f.invoke(c.byref(f), 0, (Value * len(args))(*args), len(args), c.byref(result)):
                    raise RuntimeError(result.contents.error if result else name)
                value = result.contents.value
                if value.type == 2 and value.bits:
                    return Value(type=2, bits=value.bits)
                if value.type != 7:
                    raise RuntimeError(f"unexpected result for {name}")
            finally:
                api.release_result(result)

        scene = call(b"scene.create", Value(type=4, text=b"ctypes", text_size=6))
        actor = call(b"actor.create", scene, Value(type=12))
        if engine.tick(0.0):
            raise RuntimeError(engine.last_error())
        call(b"actor.destroy", scene, actor)
        call(b"scene.destroy", scene)
        engine.request_exit()
    finally:
        if view:
            api.release_snapshot(view)
        if engine.shutdown():
            raise RuntimeError(engine.last_error())
    print("ctypes C ABI smoke passed")


if __name__ == "__main__":
    path = Path(sys.argv[1]).resolve()
    if path.is_dir():
        path = path / "bin" / "corona_sdk.dll"
    with os.add_dll_directory(str(path.parent)):
        exercise(c.CDLL(str(path)))
