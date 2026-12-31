"""Exercise only the installed C ABI, including descriptor and result lifetimes."""

import ctypes as c
import os
from pathlib import Path
import sys

U32, U64, Size, Ptr = c.c_uint32, c.c_uint64, c.c_size_t, c.c_void_p
ABI_VERSION = 7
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


class Type(c.Structure):
    _fields_ = [
        ("name", c.c_char_p), ("id", Id), ("underlying", Id), ("kind", U32),
        ("fields", Ptr), ("field_count", Size), ("properties", Ptr), ("property_count", Size),
        ("methods", c.POINTER(Function)), ("method_count", Size), ("values", Ptr),
        ("value_count", Size), ("metadata", Ptr), ("metadata_count", Size),
    ]


class Snapshot(c.Structure):
    _fields_ = [
        ("functions", c.POINTER(Function)), ("function_count", Size),
        ("types", c.POINTER(Type)), ("type_count", Size),
    ]


View = c.POINTER(Snapshot)


class Reflection(c.Structure):
    _fields_ = [
        ("header", Header),
        ("acquire", c.CFUNCTYPE(U32, c.POINTER(View))),
        ("release_snapshot", c.CFUNCTYPE(None, View)),
        ("release_result", c.CFUNCTYPE(None, ResultPtr)),
        ("retain", c.CFUNCTYPE(U32, U64, c.POINTER(U64))), ("release", c.CFUNCTYPE(U32, U64)),
        ("read_consistent", Ptr),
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
        ("tick", c.CFUNCTYPE(U32, c.c_double)),
        ("request_exit", c.CFUNCTYPE(None)), ("should_exit", c.CFUNCTYPE(c.c_uint8)),
    ]


def exercise(lib):
    lib.get_engine_api.argtypes = [U32]
    lib.get_engine_api.restype = c.POINTER(Engine)
    if lib.get_engine_api(ABI_VERSION - 1) or not lib.get_engine_api(ABI_VERSION):
        raise RuntimeError("version negotiation failed")
    engine = lib.get_engine_api(ABI_VERSION).contents
    if tuple(engine.header) != (c.sizeof(Engine), ABI_VERSION):
        raise RuntimeError("invalid engine table")
    api = engine.reflection.contents
    if tuple(api.header) != (c.sizeof(Reflection), ABI_VERSION):
        raise RuntimeError("invalid reflection table")

    desc = EngineDesc()
    engine.defaults(c.byref(desc), c.sizeof(desc))
    desc.systems = 3
    if engine.initialize(c.byref(desc)):
        raise RuntimeError(engine.last_error())
    handles = []
    view = View()
    try:
        if api.acquire(c.byref(view)):
            raise RuntimeError("snapshot unavailable")
        functions = {f.name: f for f in view.contents.functions[:view.contents.function_count]}

        for t in view.contents.types[:view.contents.type_count]:
            for i in range(t.method_count):
                functions[t.methods[i].name] = t.methods[i]

        def call(name, instance, *args):
            f = functions[name]
            result = ResultPtr()
            try:
                if f.invoke(c.byref(f), instance, (Value * len(args))(*args), len(args), c.byref(result)):
                    raise RuntimeError(result.contents.error if result else name)
                value = result.contents.value
                if value.type == 9:
                    handle = U64()
                    if api.retain(value.handle, c.byref(handle)):
                        raise RuntimeError("cannot retain object")
                    handles.append(handle)
                    return handle
                if value.type != 7:
                    raise RuntimeError(f"unexpected result for {name}")
            finally:
                api.release_result(result)

        scene = call(b"engine.create_scene", 0, Value(type=4, text=b"ctypes", text_size=6))
        actor = call(b"Scene.create_actor", scene)
        if engine.tick(0.0):
            raise RuntimeError(engine.last_error())
        call(b"Actor.destroy", actor)
        call(b"Scene.destroy", scene)
        engine.request_exit()
        if not engine.should_exit():
            raise RuntimeError("exit request was not observed")
    finally:
        for handle in reversed(handles):
            api.release(handle)
        if view:
            api.release_snapshot(view)
        if engine.shutdown():
            raise RuntimeError(engine.last_error())
    print("ctypes C ABI smoke passed")


if __name__ == "__main__":
    path = Path(sys.argv[1]).resolve()
    if path.is_dir():
        if sys.platform == "win32":
            path = path / "bin" / "corona_sdk.dll"
        elif sys.platform == "darwin":
            path = path / "lib" / "libcorona_sdk.dylib"
        else:
            path = path / "lib" / "libcorona_sdk.so"
    directory = os.add_dll_directory(str(path.parent)) if hasattr(os, "add_dll_directory") else None
    try:
        exercise(c.CDLL(str(path)))
    finally:
        if directory is not None:
            directory.close()
