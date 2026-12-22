"""Pure-FFI smoke for the installed shared SDK through Python ctypes."""

from contextlib import ExitStack
import os
import pathlib
import sys

# A relocated interpreter may need its original runtime (e.g. Conda's ffi.dll)
# for _ctypes. Restore the normal DLL search before opening CoronaEngine.
with ExitStack() as _deps:
    if hasattr(os, "add_dll_directory"):
        _home = pathlib.Path(sys.base_prefix)
        for _dir in (_home, _home / "Library/bin"):
            if _dir.is_dir():
                _deps.enter_context(os.add_dll_directory(str(_dir)))
    import ctypes


class CeHeader(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("version", ctypes.c_uint32)]


class CeEngineDesc(ctypes.Structure):
    _fields_ = [
        ("header", CeHeader),
        ("systems", ctypes.c_uint32),
        ("tick_rate", ctypes.c_uint32),
    ]


class CeSceneDesc(ctypes.Structure):
    _fields_ = [("header", CeHeader), ("name", ctypes.c_char_p)]


class CeScene(ctypes.Structure):
    _fields_ = [("bits", ctypes.c_uint64)]


class CeVec3(ctypes.Structure):
    _fields_ = [("x", ctypes.c_float), ("y", ctypes.c_float), ("z", ctypes.c_float)]


class CeEuler(ctypes.Structure):
    _fields_ = [("pitch", ctypes.c_float), ("yaw", ctypes.c_float), ("roll", ctypes.c_float)]


class CeTransform(ctypes.Structure):
    _fields_ = [
        ("position", CeVec3),
        ("rotation", CeEuler),
        ("scale", CeVec3),
    ]


class CeModel(ctypes.Structure):
    _fields_ = [("bits", ctypes.c_uint64)]


class CeGeometryDesc(ctypes.Structure):
    _fields_ = [
        ("header", CeHeader),
        ("model", ctypes.c_char_p),
        ("model_handle", CeModel),
        ("import_flags", ctypes.c_uint32),
        ("scale", ctypes.c_float),
    ]


# The Phase 1 ActorDesc prefix. The C ABI accepts this old shape; fields appended
# later are absent from header.size and must be ignored.
class CeActorDescV1(ctypes.Structure):
    _fields_ = [
        ("header", CeHeader),
        ("name", ctypes.c_char_p),
        ("guid", ctypes.c_char_p),
        ("transform", CeTransform),
        ("visible", ctypes.c_uint8),
        ("has_geometry", ctypes.c_uint8),
        ("geometry", CeGeometryDesc),
    ]


class CeActor(ctypes.Structure):
    _fields_ = [("bits", ctypes.c_uint64)]


def main() -> int:
    install_dir = pathlib.Path(sys.argv[1]).resolve()
    bin_dir = install_dir / "bin"
    if hasattr(os, "add_dll_directory"):
        # Keep the directory active for the lifetime of the runtime.
        _sdk_dll_dir = os.add_dll_directory(str(bin_dir))
    lib = ctypes.CDLL(str(bin_dir / "corona_sdk.dll"))

    lib.ce_engine_desc_default.argtypes = [ctypes.POINTER(CeEngineDesc), ctypes.c_size_t]
    lib.ce_scene_desc_default.argtypes = [ctypes.POINTER(CeSceneDesc), ctypes.c_size_t]
    lib.ce_actor_desc_default.argtypes = [ctypes.POINTER(CeActorDescV1), ctypes.c_size_t]
    lib.ce_initialize.argtypes = [ctypes.POINTER(CeEngineDesc)]
    lib.ce_initialize.restype = ctypes.c_uint32
    lib.ce_scene_create.argtypes = [ctypes.POINTER(CeSceneDesc), ctypes.POINTER(CeScene)]
    lib.ce_scene_create.restype = ctypes.c_uint32
    lib.ce_scene_destroy.argtypes = [CeScene]
    lib.ce_scene_destroy.restype = ctypes.c_uint32
    lib.ce_actor_create.argtypes = [
        CeScene,
        ctypes.POINTER(CeActorDescV1),
        ctypes.POINTER(CeActor),
    ]
    lib.ce_actor_create.restype = ctypes.c_uint32
    lib.ce_actor_destroy.argtypes = [CeScene, CeActor]
    lib.ce_actor_destroy.restype = ctypes.c_uint32
    lib.ce_tick.argtypes = [ctypes.c_double]
    lib.ce_tick.restype = ctypes.c_uint32
    lib.ce_request_exit.argtypes = []
    lib.ce_shutdown.argtypes = []
    lib.ce_shutdown.restype = ctypes.c_uint32
    lib.ce_last_error.restype = ctypes.c_char_p

    def check(status: int, what: str) -> None:
        if status != 0:
            message = lib.ce_last_error()
            raise RuntimeError(
                f"{what} failed with {status}: "
                f"{message.decode('utf-8', 'replace') if message else ''}"
            )

    if ctypes.sizeof(CeEngineDesc) != 16 or ctypes.sizeof(CeActorDescV1) != 96:
        raise RuntimeError("unexpected ctypes descriptor layout")

    engine = CeEngineDesc()
    lib.ce_engine_desc_default(ctypes.byref(engine), ctypes.sizeof(engine))
    engine.systems = 3  # Geometry | Mechanics, no window or GPU optics
    check(lib.ce_initialize(ctypes.byref(engine)), "ce_initialize")

    scene_desc = CeSceneDesc()
    lib.ce_scene_desc_default(ctypes.byref(scene_desc), ctypes.sizeof(scene_desc))
    scene_desc.name = b"ctypes-smoke"
    scene = CeScene()
    check(lib.ce_scene_create(ctypes.byref(scene_desc), ctypes.byref(scene)), "ce_scene_create")

    actor_desc = CeActorDescV1()
    lib.ce_actor_desc_default(ctypes.byref(actor_desc), ctypes.sizeof(actor_desc))
    actor_desc.name = b"ctypes-actor"
    actor_desc.guid = b"ctypes-guid"
    actor = CeActor()
    check(
        lib.ce_actor_create(scene, ctypes.byref(actor_desc), ctypes.byref(actor)),
        "ce_actor_create",
    )
    check(lib.ce_tick(0.0), "ce_tick")
    check(lib.ce_actor_destroy(scene, actor), "ce_actor_destroy")
    check(lib.ce_scene_destroy(scene), "ce_scene_destroy")
    lib.ce_request_exit()
    check(lib.ce_shutdown(), "ce_shutdown")
    print("ctypes C ABI smoke passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
