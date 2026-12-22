"""Pure-FFI smoke for the installed shared SDK through Python ctypes."""

import ctypes
import os
import pathlib
import sys


class Header(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("version", ctypes.c_uint32)]


# Only read the prefix used to enumerate the available functions.
class FunctionPrefix(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p)]


Visitor = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.POINTER(FunctionPrefix))
VisitFunctions = ctypes.CFUNCTYPE(ctypes.c_uint32, Visitor, ctypes.c_void_p)


class ReflectionPrefix(ctypes.Structure):
    _fields_ = [("header", Header), ("visit_functions", VisitFunctions)]


class EngineDesc(ctypes.Structure):
    _fields_ = [
        ("header", Header),
        ("systems", ctypes.c_uint32),
        ("tick_rate", ctypes.c_uint32),
    ]


class SceneDesc(ctypes.Structure):
    _fields_ = [("header", Header), ("name", ctypes.c_char_p)]


class Scene(ctypes.Structure):
    _fields_ = [("bits", ctypes.c_uint64)]


class Vec3(ctypes.Structure):
    _fields_ = [("x", ctypes.c_float), ("y", ctypes.c_float), ("z", ctypes.c_float)]


class Euler(ctypes.Structure):
    _fields_ = [("pitch", ctypes.c_float), ("yaw", ctypes.c_float), ("roll", ctypes.c_float)]


class Transform(ctypes.Structure):
    _fields_ = [
        ("position", Vec3),
        ("rotation", Euler),
        ("scale", Vec3),
    ]


class Model(ctypes.Structure):
    _fields_ = [("bits", ctypes.c_uint64)]


class GeometryDesc(ctypes.Structure):
    _fields_ = [
        ("header", Header),
        ("model", ctypes.c_char_p),
        ("model_handle", Model),
        ("import_flags", ctypes.c_uint32),
        ("scale", ctypes.c_float),
    ]


# The Phase 1 ActorDesc prefix. The C ABI accepts this old shape; fields appended
# later are absent from header.size and must be ignored.
class ActorDescV1(ctypes.Structure):
    _fields_ = [
        ("header", Header),
        ("name", ctypes.c_char_p),
        ("guid", ctypes.c_char_p),
        ("transform", Transform),
        ("visible", ctypes.c_uint8),
        ("has_geometry", ctypes.c_uint8),
        ("geometry", GeometryDesc),
    ]


class Actor(ctypes.Structure):
    _fields_ = [("bits", ctypes.c_uint64)]


def main() -> int:
    install_dir = pathlib.Path(sys.argv[1]).resolve()
    bin_dir = install_dir / "bin"
    if hasattr(os, "add_dll_directory"):
        os.add_dll_directory(str(bin_dir))
    lib = ctypes.CDLL(str(bin_dir / "corona_sdk.dll"))

    lib.abi_version.restype = ctypes.c_uint32
    lib.get_reflection_api.argtypes = [ctypes.c_uint32]
    lib.get_reflection_api.restype = ctypes.POINTER(Header)
    api = lib.get_reflection_api(2)
    if lib.abi_version() != 2 or not api or api.contents.version != 2 or lib.get_reflection_api(1):
        raise RuntimeError("unexpected reflection ABI version")

    if api.contents.size < ctypes.sizeof(ReflectionPrefix):
        raise RuntimeError("truncated reflection table")
    reflection = ctypes.cast(api, ctypes.POINTER(ReflectionPrefix)).contents

    lib.engine_desc_default.argtypes = [ctypes.POINTER(EngineDesc), ctypes.c_size_t]
    lib.scene_desc_default.argtypes = [ctypes.POINTER(SceneDesc), ctypes.c_size_t]
    lib.actor_desc_default.argtypes = [ctypes.POINTER(ActorDescV1), ctypes.c_size_t]
    lib.engine_initialize.argtypes = [ctypes.POINTER(EngineDesc)]
    lib.engine_initialize.restype = ctypes.c_uint32
    lib.scene_create.argtypes = [ctypes.POINTER(SceneDesc), ctypes.POINTER(Scene)]
    lib.scene_create.restype = ctypes.c_uint32
    lib.scene_destroy.argtypes = [Scene]
    lib.scene_destroy.restype = ctypes.c_uint32
    lib.actor_create.argtypes = [
        Scene,
        ctypes.POINTER(ActorDescV1),
        ctypes.POINTER(Actor),
    ]
    lib.actor_create.restype = ctypes.c_uint32
    lib.actor_destroy.argtypes = [Scene, Actor]
    lib.actor_destroy.restype = ctypes.c_uint32
    lib.engine_tick.argtypes = [ctypes.c_double]
    lib.engine_tick.restype = ctypes.c_uint32
    lib.engine_request_exit.argtypes = []
    lib.engine_shutdown.argtypes = []
    lib.engine_shutdown.restype = ctypes.c_uint32
    lib.engine_last_error.restype = ctypes.c_char_p

    def check(status: int, what: str) -> None:
        if status != 0:
            message = lib.engine_last_error()
            raise RuntimeError(
                f"{what} failed with {status}: "
                f"{message.decode('utf-8', 'replace') if message else ''}"
            )

    if ctypes.sizeof(EngineDesc) != 16 or ctypes.sizeof(ActorDescV1) != 96:
        raise RuntimeError("unexpected ctypes descriptor layout")

    engine = EngineDesc()
    lib.engine_desc_default(ctypes.byref(engine), ctypes.sizeof(engine))
    engine.systems = 3  # Geometry | Mechanics, no window or GPU optics
    check(lib.engine_initialize(ctypes.byref(engine)), "engine_initialize")

    names = []

    @Visitor
    def collect_name(_user, function):
        names.append(function.contents.name)

    if reflection.visit_functions(collect_name, None) or b"scene.create" not in names:
        raise RuntimeError("missing reflected scene functions")

    scene_desc = SceneDesc()
    lib.scene_desc_default(ctypes.byref(scene_desc), ctypes.sizeof(scene_desc))
    scene_desc.name = b"ctypes-smoke"
    scene = Scene()
    check(lib.scene_create(ctypes.byref(scene_desc), ctypes.byref(scene)), "scene_create")

    actor_desc = ActorDescV1()
    lib.actor_desc_default(ctypes.byref(actor_desc), ctypes.sizeof(actor_desc))
    actor_desc.name = b"ctypes-actor"
    actor_desc.guid = b"ctypes-guid"
    actor = Actor()
    check(
        lib.actor_create(scene, ctypes.byref(actor_desc), ctypes.byref(actor)),
        "actor_create",
    )
    check(lib.engine_tick(0.0), "engine_tick")
    check(lib.actor_destroy(scene, actor), "actor_destroy")
    check(lib.scene_destroy(scene), "scene_destroy")
    lib.engine_request_exit()
    check(lib.engine_shutdown(), "engine_shutdown")
    print("ctypes C ABI smoke passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
