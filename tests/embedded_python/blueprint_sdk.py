"""Small reflected SDK for headless compiler and editor tests."""
import json
from pathlib import Path
import sys
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

import blueprint_catalog


def method(owner, *types):
    def decorate(fn):
        fn.__reflection__ = dict(kind="method", owner=owner, parameter_types=types, return_type="void")
        return fn
    return decorate


def prop(type):
    return SimpleNamespace(__reflection__=dict(kind="property", owner="Actor", writable=True, type=type))


class Actor:
    name = prop("string")
    animation = prop("AnimationState")
    visible = prop("bool")
    position = prop("Vec3")
    rotation = prop("Rotation")
    transform = prop("Transform")

    @method("Actor")
    def destroy(self): ...

    @method("Actor", "string", "double")
    def play_animation(self, clip, blend_seconds=0.2): ...

    @method("Actor", "bool")
    def pause_animation(self, paused): ...

    @method("Actor")
    def stop_animation(self): ...

    @method("Actor", "double")
    def set_animation_speed(self, speed): ...

    @method("Actor", "bool")
    def set_animation_loop(self, loop): ...


class Camera:
    pose = SimpleNamespace(__reflection__=dict(kind="property", owner="Camera", writable=True, type="Pose"))

    @method("Camera")
    def activate(self): ...


class Scene:
    @method("Scene", "string", "string", "ActorDesc")
    def create_actor(self, name="", guid="", desc=None): ...

    @method("Scene", "SoundDesc", "uint32")
    def play_sound(self, desc, source=0): ...


SDK = SimpleNamespace(Actor=Actor, Scene=Scene, Camera=Camera, __reflection__={
    "functions": dict.fromkeys(("vec3", "rotation", "transform", "actor_desc", "geometry_desc", "sound_desc"))
})


def install(monkeypatch):
    monkeypatch.setattr(blueprint_catalog.native, "load", lambda: SDK)


if __name__ == "__main__":
    print(json.dumps(blueprint_catalog.describe_catalog(blueprint_catalog.build_catalog(SDK))))
