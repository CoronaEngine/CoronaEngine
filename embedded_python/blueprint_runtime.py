"""Run generated blueprint modules.

The game runtime loads ``blueprints/*.py``, calls the four handler kinds and drives generator
handlers one frame at a time. ``ctx`` is the only surface generated code sees, and it lives
here beside the generator so the two cannot drift.
"""
from __future__ import annotations

import hashlib
import logging
from dataclasses import dataclass
from pathlib import Path

import collision

logger = logging.getLogger("blueprint")

HANDLER_KINDS = ("start", "tick", "key_down", "key_up", "interact",
                  "message", "mouse_down", "mouse_up", "animation_end", "asset_ready",
                  "trigger_enter", "trigger_exit")


@dataclass
class _Module:
    blueprint_id: str
    name: str
    path: Path
    namespace: dict
    line_map: dict

    def handlers(self, kind):
        table = self.namespace.get("HANDLERS")
        if not isinstance(table, dict):
            return ()
        handlers = table.get(kind)
        return handlers if isinstance(handlers, (list, tuple)) else ()


@dataclass
class _Invocation:
    module: _Module
    kind: str
    handler: object
    generator: object
    remaining: float = 0.0


class BlueprintRuntime:
    """Owns the loaded modules and the handler invocations waiting on a timer."""

    def __init__(self, ctx):
        self.ctx = ctx
        self.modules = []
        self._active = []
        self._directory = None
        self._signatures = {}

    # ---- loading -------------------------------------------------------
    def load(self, directory):
        """Load every ``*.py`` module in `directory`; returns how many loaded."""
        self.clear()
        folder = Path(directory)
        self._directory = folder
        if not folder.is_dir():
            return 0
        for path in self._module_paths(folder):
            self._signatures[path] = self._digest(path)
            module = self._load_one(path)
            if module is not None:
                self.modules.append(module)
        self.modules.sort(key=lambda module: module.path)
        logger.info("event=blueprint.loaded modules=%d", len(self.modules))
        return len(self.modules)

    @staticmethod
    def _module_paths(folder):
        return [path for path in sorted(folder.glob("*.py"))
                if not path.name.startswith(".")]

    @staticmethod
    def _digest(path):
        try:
            return hashlib.sha256(path.read_bytes()).digest()
        except OSError:
            return None

    def reload_changed(self):
        """Reload modules whose file changed; returns how many files were applied.

        The game stays alive: no ``start`` replay, unchanged modules keep their state, and
        waiting generators of a replaced/removed module are cancelled. A module that fails to
        compile keeps its previous version loaded.
        """
        if self._directory is None or not self._directory.is_dir():
            return 0
        current = {path: self._digest(path) for path in self._module_paths(self._directory)}
        removed = {path for path in self._signatures if path not in current}
        if removed:
            self._signatures = {path: value for path, value in self._signatures.items()
                                if path not in removed}
            self._drop_modules(removed)
        changed = len(removed)
        for path, digest in current.items():
            if self._signatures.get(path) == digest:
                continue
            self._signatures[path] = digest
            module = self._load_one(path)
            if module is None:
                continue
            self._drop_modules({path})
            self.modules.append(module)
            self.modules.sort(key=lambda item: item.path)
            changed += 1
        if changed:
            logger.info("event=blueprint.reloaded changed=%d", changed)
        return changed

    def _drop_modules(self, paths):
        self.modules = [module for module in self.modules if module.path not in paths]
        self._active = [entry for entry in self._active if entry.module.path not in paths]

    def _load_one(self, path):
        try:
            source = path.read_text(encoding="utf-8")
            namespace = {"__name__": f"blueprint_{path.stem}", "__file__": str(path)}
            exec(compile(source, str(path), "exec"), namespace)
        except Exception:
            logger.exception("event=blueprint.load_failed path=%s", path.name)
            return None
        handlers = namespace.get("HANDLERS")
        if not isinstance(handlers, dict):
            logger.error("event=blueprint.load_failed path=%s detail=no HANDLERS", path.name)
            return None
        line_map = {}
        raw_map = namespace.get("__line_map__")
        if isinstance(raw_map, dict):
            for line, node in raw_map.items():
                try:
                    line_map[int(line)] = str(node)
                except (TypeError, ValueError):
                    continue
        return _Module(
            blueprint_id=str(namespace.get("__blueprint_id__") or path.stem),
            name=str(namespace.get("__blueprint_name__") or path.stem),
            path=path,
            namespace=namespace,
            line_map=line_map,
        )

    def clear(self):
        self.modules = []
        self._active = []
        self._directory = None
        self._signatures = {}

    def module_ids(self):
        return [module.blueprint_id for module in self.modules]

    # ---- dispatch ------------------------------------------------------
    def start(self):
        for module in self.modules:
            for handler in module.handlers("start"):
                self._invoke(module, "start", handler)

    def tick(self, dt):
        dt = max(0.0, float(dt))
        self._advance(dt)
        for module in self.modules:
            for handler in module.handlers("tick"):
                if self._is_active(module, handler):
                    # 上一帧还在 wait：同一处理函数不重入，等它跑完。
                    continue
                self._invoke(module, "tick", handler, dt=dt)

    def key_down(self, event):
        self._dispatch("key_down", event)

    def key_up(self, event):
        self._dispatch("key_up", event)

    def interact(self, event):
        self._dispatch("interact", event)

    def message(self, event):
        self._dispatch("message", event)

    def mouse_down(self, event):
        self._dispatch("mouse_down", event)

    def mouse_up(self, event):
        self._dispatch("mouse_up", event)

    def animation_end(self, event):
        self._dispatch("animation_end", event)

    def asset_ready(self, event):
        self._dispatch("asset_ready", event)

    def trigger_enter(self, event):
        self._dispatch("trigger_enter", event)

    def trigger_exit(self, event):
        self._dispatch("trigger_exit", event)

    def has_handlers(self, kind):
        return any(module.handlers(kind) for module in self.modules)

    def _dispatch(self, kind, event):
        for module in self.modules:
            for handler in module.handlers(kind):
                self._invoke(module, kind, handler, event=event)

    # ---- invocation ----------------------------------------------------
    def _invoke(self, module, kind, handler, event=None, dt=0.0):
        try:
            if kind == "tick":
                result = handler(self.ctx, dt)
            elif kind in ("key_down", "key_up", "interact", "message",
                          "mouse_down", "mouse_up", "animation_end", "asset_ready",
                          "trigger_enter", "trigger_exit"):
                result = handler(self.ctx, event)
            else:
                result = handler(self.ctx)
        except Exception as error:
            self._report(module, handler, error)
            return
        if not hasattr(result, "__next__"):
            return
        entry = _Invocation(module=module, kind=kind, handler=handler, generator=result)
        if self._step(entry):
            self._active.append(entry)

    def _step(self, entry):
        try:
            value = next(entry.generator)
        except StopIteration:
            return False
        except Exception as error:
            self._report(entry.module, entry.handler, error)
            return False
        entry.remaining = float(value) if isinstance(value, (int, float)) else 0.0
        return True

    def _advance(self, dt):
        still = []
        for entry in self._active:
            entry.remaining -= dt
            if entry.remaining > 0:
                still.append(entry)
                continue
            if self._step(entry):
                still.append(entry)
        self._active = still

    def _is_active(self, module, handler):
        return any(entry.module is module and entry.handler is handler for entry in self._active)

    # ---- diagnostics ---------------------------------------------------
    def _report(self, module, handler, error):
        node = self._node_for(module, error)
        name = getattr(handler, "__name__", "handler")
        logger.error(
            "event=blueprint.error id=%s handler=%s node=%s detail=%s",
            module.blueprint_id, name, node or "-", error)

    @staticmethod
    def _node_for(module, error):
        line_map = module.line_map or {}
        if not line_map:
            return None
        traceback = getattr(error, "__traceback__", None)
        node = None
        while traceback is not None:
            if traceback.tb_lineno in line_map:
                node = line_map[traceback.tb_lineno]
            traceback = traceback.tb_next
        return node


class BridgeContext:
    """The ``ctx`` generated code sees: scene data through the existing bridge only."""

    def __init__(self, scene, call=None, on_game_state=None, on_hud=None,
                 on_broadcast=None):
        self.scene = scene
        self._call = call
        self._on_game_state = on_game_state
        self._on_hud = on_hud
        self._on_broadcast = on_broadcast
        self._actors = None

    def _invoke(self, name, *args):
        if self._call is None:
            import bridge

            return bridge.call(name, *args)
        return self._call(name, *args)

    # ---- logging and time ----------------------------------------------
    def log(self, text):
        logger.info("%s", text)

    def wait(self, seconds):
        yield max(0.0, float(seconds))

    # ---- actor resolution ----------------------------------------------
    def _actor_map(self, refresh=False):
        if self._actors is None or refresh:
            rows = self._invoke("actor.list", self.scene) or []
            self._actors = {
                str(row.get("guid")): row.get("id")
                for row in rows
                if isinstance(row, dict) and row.get("guid")
            }
        return self._actors

    def _actor_id(self, guid):
        if not guid:
            return None
        found = self._actor_map().get(str(guid))
        if found is None:
            found = self._actor_map(refresh=True).get(str(guid))
        if found is None:
            # 解析不到的 GUID（含旧版数字 id）不猜：记一条日志，这次调用什么也不做。
            logger.warning("event=blueprint.actor_missing scene=%s guid=%s", self.scene, guid)
        return found

    def _transform(self, actor):
        transform = self._invoke("actor.transform", self.scene, actor) or {}
        if not isinstance(transform, dict):
            transform = {}
        return {
            "position": list(transform.get("position") or [0.0, 0.0, 0.0]),
            "rotation": dict(transform.get("rotation") or {}),
            "scale": list(transform.get("scale") or [1.0, 1.0, 1.0]),
        }

    def _set_transform(self, guid, transform):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.set_transform", self.scene, actor, transform)

    # ---- actions -------------------------------------------------------
    def move_actor(self, guid, dx, dy, dz):
        actor = self._actor_id(guid)
        if actor is None:
            return
        transform = self._transform(actor)
        position = transform["position"]
        position = [position[0] + float(dx), position[1] + float(dy), position[2] + float(dz)]
        transform["position"] = position
        self._invoke("actor.set_transform", self.scene, actor, transform)

    def set_position(self, guid, x, y, z):
        actor = self._actor_id(guid)
        if actor is None:
            return
        transform = self._transform(actor)
        transform["position"] = [float(x), float(y), float(z)]
        self._invoke("actor.set_transform", self.scene, actor, transform)

    def set_rotation(self, guid, pitch, yaw, roll):
        actor = self._actor_id(guid)
        if actor is None:
            return
        transform = self._transform(actor)
        transform["rotation"] = {"pitch": float(pitch), "yaw": float(yaw), "roll": float(roll)}
        self._invoke("actor.set_transform", self.scene, actor, transform)

    def set_scale(self, guid, sx, sy, sz):
        actor = self._actor_id(guid)
        if actor is None:
            return
        transform = self._transform(actor)
        transform["scale"] = [float(sx), float(sy), float(sz)]
        self._invoke("actor.set_transform", self.scene, actor, transform)

    def set_visible(self, guid, visible):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.set_visible", self.scene, actor, bool(visible))

    def create_actor(self, model, x, y, z):
        created = self._invoke("actor.create", self.scene, {
            "name": str(model or ""),
            "transform": {"position": [float(x), float(y), float(z)]},
            "geometry": {"model": str(model or "")},
        })
        if created is None:
            return ""
        try:
            info = self._invoke("actor.info", self.scene, created) or {}
        except Exception:
            info = {}
        guid = str(info.get("guid") or "")
        self._actor_map(refresh=True)
        return guid

    def destroy_actor(self, guid):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.destroy", self.scene, actor)
        self._actor_map(refresh=True)

    def switch_camera(self, index):
        cameras = self._invoke("camera.list", self.scene) or []
        try:
            chosen = cameras[int(index)]
        except (IndexError, TypeError, ValueError):
            logger.warning("event=blueprint.camera_missing scene=%s index=%s", self.scene, index)
            return
        self._invoke("camera.set_active", self.scene, chosen.get("id"))

    def play_animation(self, guid, clip, blend_seconds):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.play_animation", self.scene, actor, str(clip or ""),
                     float(blend_seconds))

    def pause_animation(self, guid, paused):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.pause_animation", self.scene, actor, bool(paused))

    def stop_animation(self, guid):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.stop_animation", self.scene, actor)

    def set_animation_speed(self, guid, speed):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.set_animation_speed", self.scene, actor, float(speed))

    def set_animation_loop(self, guid, loop):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.set_animation_loop", self.scene, actor, bool(loop))

    def animation_state(self, guid):
        actor = self._actor_id(guid)
        if actor is None:
            return {}
        return self._invoke("actor.animation_state", self.scene, actor) or {}

    def asset_state(self, guid):
        actor = self._actor_id(guid)
        if actor is None:
            return {}
        return self._invoke("actor.asset_state", self.scene, actor) or {}

    def move(self, guid, velocity, dt, jump=False, turn=False, facing=0.0):
        actor = self._actor_id(guid)
        if actor is None:
            return
        self._invoke("actor.move", self.scene, actor, {
            "velocity": [float(velocity[0]), float(velocity[1]), float(velocity[2])],
            "dt": float(dt),
            "jump": bool(jump),
            "turn": bool(turn),
            "facing": float(facing),
        })

    def move_state(self, guid):
        actor = self._actor_id(guid)
        if actor is None:
            return {}
        return self._invoke("actor.move_state", self.scene, actor) or {}

    def create_trigger(self, guid, radius, name):
        actor = self._actor_id(guid)
        if actor is None:
            return 0
        return self._invoke("scene.create_trigger", self.scene, actor,
                            float(radius), str(name))

    def destroy_trigger(self, trigger_id):
        self._invoke("scene.destroy_trigger", self.scene, int(trigger_id))

    def poll_triggers(self, observer):
        actor = self._actor_id(observer)
        if actor is None:
            return []
        return self._invoke("scene.poll_triggers", self.scene, actor) or []

    def poll_actor_events(self):
        return self._invoke("scene.poll_actor_events", self.scene) or []

    def bounds(self, guid):
        actor = self._actor_id(guid)
        if actor is None:
            return None
        return self._invoke("actor.bounds", self.scene, actor)

    def raycast(self, origin, direction, max_distance=100.0):
        normalized = collision.normalize(direction)
        if normalized is None:
            return {"hit": False}
        best = None
        for actor in self.actors():
            guid = str(actor.get("guid") or "")
            if not guid:
                continue
            distance = collision.ray_aabb(origin, normalized, float(max_distance),
                                          collision.aabb(self.bounds(guid)))
            if distance is not None and (best is None or distance < best[0]):
                best = (distance, guid)
        if best is None:
            return {"hit": False}
        return {"hit": True, "distance": best[0], "target": best[1]}

    def overlap_sphere(self, center, radius):
        found = []
        for actor in self.actors():
            guid = str(actor.get("guid") or "")
            if not guid:
                continue
            if collision.sphere_aabb(center, float(radius),
                                     collision.aabb(self.bounds(guid))):
                found.append({"guid": guid, "name": actor.get("name")})
        return found

    # ---- cameras -------------------------------------------------------
    def cameras(self):
        return self._invoke("camera.list", self.scene) or []

    def actors(self):
        return self._invoke("actor.list", self.scene) or []

    def win(self):
        if self._on_game_state is not None:
            self._on_game_state("won")

    def lose(self):
        if self._on_game_state is not None:
            self._on_game_state("lost")

    def set_hud(self, slot, text):
        if self._on_hud is not None:
            self._on_hud(str(slot), str(text))

    def broadcast(self, message):
        if self._on_broadcast is not None:
            self._on_broadcast(str(message))

    def camera_pose(self, camera):
        info = self._invoke("camera.info", self.scene, camera) or {}
        return info.get("pose") or {}

    def set_camera_pose(self, camera, position, forward, world_up=(0.0, 1.0, 0.0), fov=45.0):
        pose = {
            "position": [float(value) for value in position],
            "forward": [float(value) for value in forward],
            "world_up": [float(value) for value in world_up],
            "fov": float(fov),
        }
        self._invoke("camera.set_pose", self.scene, camera, pose)

    def play_sound(self, path, source_guid, loop, volume):
        sound = {"path": str(path or ""), "loop": bool(loop), "volume": float(volume)}
        if source_guid:
            actor = self._actor_id(source_guid)
            if actor is None:
                return None
            sound["source"] = actor
        return self._invoke("scene.play_sound", self.scene, sound)

    def position(self, guid):
        actor = self._actor_id(guid)
        if actor is None:
            return (0.0, 0.0, 0.0)
        position = self._transform(actor)["position"]
        return (float(position[0]), float(position[1]), float(position[2]))
