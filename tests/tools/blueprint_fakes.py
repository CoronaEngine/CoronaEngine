"""Reflected object doubles for controller and game session tests."""
from collections import namedtuple
from types import SimpleNamespace

Vec3 = namedtuple("Vec3", "x y z")


class Camera:
    def __init__(self, context, camera_id):
        self.context, self.id = context, camera_id

    @property
    def pose(self):
        return SimpleNamespace()

    @pose.setter
    def pose(self, value):
        self.context.poses.append({"camera": self.id, "position": list(value.position),
                                   "forward": list(value.forward), "world_up": list(value.world_up),
                                   "fov": value.fov})


class Player:
    def __init__(self, context, guid):
        self.context, self.id = context, guid

    @property
    def position(self):
        return Vec3(*self.context.position_value)

    @position.setter
    def position(self, value):
        self.context.position_value = list(value)
        self.context.moved.append(tuple(value))

    @property
    def move_state(self):
        state = self.context.move_state_value.copy()
        state["position"] = Vec3(*state["position"])
        return SimpleNamespace(**state)

    def move(self, motion):
        ctx = self.context
        ctx.move_calls.append({"velocity": tuple(motion.velocity), "dt": motion.dt, "jump": motion.jump})
        ctx.position_value[0] += motion.velocity.x * motion.dt
        ctx.position_value[2] += motion.velocity.z * motion.dt
        ctx.move_state_value = {"valid": True, "in_flight": False, "grounded": True,
                                "position": list(ctx.position_value)}


class ReflectedContext:
    sdk = SimpleNamespace(vec3=Vec3, move_input=SimpleNamespace)

    @property
    def scene(self):
        return self

    @property
    def cameras(self):
        return [Camera(self, row["id"]) for row in self.cameras_value]

    def actor(self, guid):
        return Player(self, guid)
