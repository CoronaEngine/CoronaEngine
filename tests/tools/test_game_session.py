"""Additional tests for the game runtime: controller, pause and restart.

Appended to the existing suite; kept in a separate file so the input/event tests stay
focused.
"""
import json
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import blueprint_codegen  # noqa: E402
import game_runtime  # noqa: E402


class FakeContext:
    game_state_callback = None
    hud_callback = None
    broadcast_callback = None

    def win(self):
        if self.game_state_callback is not None:
            self.game_state_callback("won")

    def lose(self):
        if self.game_state_callback is not None:
            self.game_state_callback("lost")

    def set_hud(self, slot, text):
        if self.hud_callback is not None:
            self.hud_callback(slot, text)

    def broadcast(self, message):
        if self.broadcast_callback is not None:
            self.broadcast_callback(message)

    def __init__(self):
        self.logs = []
        self.position_value = [0.0, 0.0, 0.0]
        self.moved = []
        self.cameras_value = [{"id": 7, "active": True}]
        self.poses = []
        self.actors_value = [
            {"guid": "g-1", "name": "Player", "transform": {"position": [0.0, 0.0, 0.0]}},
            {"guid": "g-2", "name": "Wolf", "transform": {"position": [0.0, 0.0, 2.0]}},
        ]
        self.asset_states = {}
        self.animation_states = {}
        self.bounds_values = {}
        self.move_calls = []
        self.move_state_value = {
            "valid": False, "in_flight": False, "grounded": False,
            "position": list(self.position_value),
        }
        self._ready_seen = set()
        self._finished_seen = set()
        self._triggers = {}
        self._next_trigger_id = 1

    def log(self, text):
        self.logs.append(text)

    def wait(self, seconds):
        yield float(seconds)

    def position(self, guid):
        return tuple(self.position_value)

    def set_position(self, guid, x, y, z):
        self.position_value = [x, y, z]
        self.moved.append((x, y, z))

    def move(self, guid, velocity, dt, jump=False, turn=False, facing=0.0):
        self.move_calls.append({"velocity": tuple(velocity), "dt": dt, "jump": jump})
        self.position_value[0] += velocity[0] * dt
        self.position_value[2] += velocity[2] * dt
        self.move_state_value = {
            "valid": True, "in_flight": False, "grounded": True,
            "position": list(self.position_value),
        }

    def move_state(self, guid):
        return dict(self.move_state_value)

    def create_trigger(self, guid, radius, name):
        trigger_id = self._next_trigger_id
        self._next_trigger_id += 1
        self._triggers[trigger_id] = {
            "target": guid, "radius": float(radius), "name": name, "inside": False,
        }
        return trigger_id

    def destroy_trigger(self, trigger_id):
        self._triggers.pop(trigger_id, None)

    def poll_triggers(self, observer):
        events = []
        point = self.position(observer)
        for trigger_id, trigger in self._triggers.items():
            target = trigger["target"]
            box = self.bounds_values.get(target)
            if box is not None:
                low, high = box["min"], box["max"]
                radius = trigger["radius"]
                inside = all(low[i] - radius <= point[i] <= high[i] + radius
                             for i in range(3))
            else:
                target_position = self.position(target)
                distance = sum((point[i] - target_position[i]) ** 2
                               for i in range(3)) ** 0.5
                inside = distance <= trigger["radius"]
            if inside == trigger["inside"]:
                continue
            trigger["inside"] = inside
            events.append({"id": trigger_id, "name": trigger["name"],
                           "target": target, "entered": inside})
        return events

    def poll_actor_events(self):
        events = []
        for actor in self.actors_value:
            guid = str(actor.get("guid") or "")
            if not guid:
                continue
            state = self.animation_states.get(guid, {})
            asset = self.asset_states.get(guid)
            ready = asset == 2 or str(asset).lower() == "ready" or \
                str(state.get("load_status") or "") == "ready"
            if ready and guid not in self._ready_seen:
                self._ready_seen.add(guid)
                events.append({"target": guid, "kind": "asset_ready"})
            finished = bool(state.get("finished"))
            if finished and guid not in self._finished_seen:
                self._finished_seen.add(guid)
                events.append({"target": guid, "kind": "animation_end",
                               "clip": state.get("current_clip")})
            elif not finished:
                self._finished_seen.discard(guid)
        return events

    def cameras(self):
        return self.cameras_value

    def actors(self):
        return self.actors_value

    def asset_state(self, guid):
        return self.asset_states.get(guid, 0)

    def animation_state(self, guid):
        return self.animation_states.get(guid, {})

    def bounds(self, guid):
        return self.bounds_values.get(guid)

    def set_camera_pose(self, camera, position, forward, world_up=(0.0, 1.0, 0.0), fov=45.0):
        self.poses.append({"camera": camera, "position": list(position),
                           "forward": list(forward), "fov": fov})


class FakeEngine:
    def __init__(self):
        self.calls = []

    def __call__(self, name, *args):
        self.calls.append((name, args))
        return None


class FakeInput:
    def __init__(self):
        self.events = []
        self.modes = []

    def take(self):
        events, self.events = self.events, []
        return events

    def set_mode(self, mode):
        self.modes.append(mode)


def node(node_type, node_id, fields=None):
    return {"id": node_id, "type": node_type, "position": {"x": 0, "y": 0},
            "fields": dict(fields or {})}


def edge(edge_id, source, source_port, target, target_port):
    return {"id": edge_id, "source": source, "sourcePort": source_port,
            "target": target, "targetPort": target_port}


def write_blueprint(project, nodes, edges=None, blueprint_id="bp-game-000001"):
    compiled = blueprint_codegen.compile_graph(
        {"version": 1, "nodes": nodes, "edges": list(edges or [])}, [],
        blueprint_id=blueprint_id, blueprint_name="游戏")
    assert compiled["ok"], compiled["diagnostics"]
    folder = Path(project) / "blueprints"
    folder.mkdir(parents=True, exist_ok=True)
    (folder / f"{blueprint_id}.py").write_text(compiled["source"], encoding="utf-8")


def write_config(project, **overrides):
    config = {
        "player": "g-1",
        "camera": 0,
        "move_speed": 2.0,
        "camera_distance": 4.0,
        "camera_height": 1.5,
        "look_sensitivity": 0.01,
        "triggers": [],
    }
    config.update(overrides)
    (Path(project) / "game.json").write_text(json.dumps(config), encoding="utf-8")


def make_runtime(project, nodes=None, edges=None, *, with_config=True, scene=3, triggers=None):
    write_blueprint(project, nodes or [node("on_tick", "n1")], edges)
    if with_config:
        write_config(project, triggers=triggers or [])
    context = FakeContext()
    engine = FakeEngine()
    feed = FakeInput()
    opened = []
    closed = []

    def open_project(path):
        opened.append(path)
        return {"scene": scene, "project_path": str(path)}

    runtime = game_runtime.GameRuntime(
        call=engine,
        open_project=open_project,
        close_project=lambda: closed.append(True),
        context_factory=lambda _scene: context,
        take_input=feed.take,
        set_input_mode=feed.set_mode,
        user_data_dir=Path(project) / "user-data",
    )
    context.game_state_callback = runtime._set_game_state
    context.hud_callback = runtime._set_hud
    context.broadcast_callback = runtime._broadcast
    info = runtime.start(project)
    return runtime, context, feed, info, opened, closed


def test_holding_w_moves_the_player_every_frame(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(tmp_path)

    feed.events.append({"kind": "keyDown", "code": "KeyW"})
    runtime.update()
    first = context.position_value[:]
    runtime.update()

    assert first[2] > 0.0
    assert context.position_value[2] > first[2]
    assert runtime.info()["player"]["z"] > 0.0


def test_key_up_stops_movement(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(tmp_path)

    feed.events.append({"kind": "keyDown", "code": "KeyW"})
    runtime.update()
    feed.events.append({"kind": "keyUp", "code": "KeyW"})
    runtime.update()
    stopped = context.position_value[:]
    runtime.update()

    assert context.position_value == stopped


def test_mouse_look_updates_the_view_and_camera(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(tmp_path)

    feed.events.append({"kind": "mouse", "event": "move", "dx": 100.0, "dy": 0.0})
    runtime.update()

    assert runtime.info()["view"]["yaw"] == pytest.approx(1.0)
    assert context.poses[-1]["camera"] == 7


def test_escape_pauses_and_resume_unpauses(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [node("on_tick", "n1"), node("log", "n2", {"TEXT": "tick"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    feed.events.append({"kind": "keyDown", "code": "Escape"})
    runtime.update()
    assert runtime.info()["paused"] is True
    assert runtime.info()["ui"] is True
    ticks = len(context.logs)

    runtime.update()
    feed.events.append({"kind": "keyDown", "code": "KeyW"})
    runtime.update()
    assert len(context.logs) == ticks  # 暂停时不再 tick
    assert context.position_value == [0.0, 0.0, 0.0]

    runtime.menu({"open": False})
    runtime.update()
    assert runtime.info()["paused"] is False
    assert context.logs[-1] == "tick"


def test_restart_reopens_the_project_and_resumes_gameplay(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(tmp_path)
    feed.events.append({"kind": "keyDown", "code": "KeyW"})
    runtime.update()
    feed.events.append({"kind": "keyDown", "code": "Escape"})
    runtime.update()

    runtime.restart()

    assert len(opened) == 2
    assert closed == [True]
    assert runtime.info()["ui"] is False
    assert runtime.info()["paused"] is False
    assert runtime.info()["scene"] == 3


def test_missing_config_leaves_the_game_without_a_controller(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(tmp_path, with_config=False)

    feed.events.append({"kind": "keyDown", "code": "KeyW"})
    runtime.update()

    assert context.position_value == [0.0, 0.0, 0.0]
    assert runtime.controller is None


def test_e_interacts_with_the_nearest_actor_in_front(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [node("on_interact", "n1"), node("log", "n2", {"TEXT": "interacted"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    runtime.update()
    assert runtime.info()["prompt"] == "按 E 与 Wolf 交互"

    feed.events.append({"kind": "keyDown", "code": "KeyE"})
    runtime.update()
    assert context.logs == ["interacted"]


def test_win_node_ends_the_level(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [node("on_start", "n1"), node("win", "n2")],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    assert runtime.info()["state"] == "won"
    assert runtime.info()["paused"] is True
    assert runtime.info()["ui"] is True


def test_save_and_load_restore_player_and_variables(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(tmp_path)

    feed.events.append({"kind": "keyDown", "code": "KeyW"})
    runtime.update()
    runtime.update()
    saved_z = runtime.controller.state()["z"]
    assert saved_z > 0.0
    runtime.runtime.modules[0].namespace["score"] = 5
    assert runtime.save()["saved"] is True
    assert (Path(tmp_path) / "user-data" / "save.json").is_file()
    assert not (Path(tmp_path) / "save.json").exists()

    feed.events.append({"kind": "keyUp", "code": "KeyW"})
    runtime.update()
    feed.events.append({"kind": "keyDown", "code": "KeyW"})
    runtime.update()
    assert runtime.controller.state()["z"] > saved_z

    loaded = runtime.load()
    assert loaded["loaded"] is True
    assert runtime.runtime.modules[0].namespace["score"] == 5
    assert runtime.controller.state()["z"] == pytest.approx(saved_z)
    assert runtime.info()["paused"] is False
    assert runtime.info()["ui"] is False


def test_restart_resets_the_game_state(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [node("on_interact", "n1"), node("win", "n2")],
        [edge("e1", "n1", "then", "n2", "exec")],
    )
    runtime._set_game_state("won")
    assert runtime.info()["state"] == "won"

    runtime.restart()

    assert runtime.info()["state"] == "playing"
    assert runtime.info()["paused"] is False


def test_mouse_down_dispatches_and_updates_the_hud(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [
            node("on_mouse_down", "n1", {"BUTTON": "left"}),
            node("log", "n2", {"TEXT": "clicked"}),
            node("set_hud", "n3", {"SLOT": "分数", "TEXT": "1"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n2", "then", "n3", "exec"),
        ],
    )

    feed.events.append({"kind": "mouse", "event": "down", "button": "left"})
    runtime.update()

    assert context.logs == ["clicked"]
    assert runtime.info()["hud"] == [{"slot": "分数", "text": "1"}]


def test_broadcast_reaches_another_blueprint(tmp_path):
    write_blueprint(
        tmp_path,
        [node("on_message", "n1", {"MESSAGE": "ping"}),
         node("log", "n2", {"TEXT": "got ping"})],
        [edge("e1", "n1", "then", "n2", "exec")],
        blueprint_id="bp-game-000002",
    )
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [node("on_start", "n1"), node("broadcast", "n2", {"MESSAGE": "ping"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    assert "got ping" in context.logs


def _poll_updates(runtime, times=6):
    for _ in range(times):
        runtime.update()


def test_asset_ready_fires_once(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [node("on_asset_ready", "n1"), node("log", "n2", {"TEXT": "ready"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )
    context.asset_states["g-2"] = 2
    _poll_updates(runtime)
    _poll_updates(runtime)

    assert context.logs.count("ready") == 1


def test_animation_end_fires_on_the_finish_edge(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [node("on_animation_end", "n1"), node("log", "n2", {"TEXT": "ended"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )
    context.animation_states["g-2"] = {"finished": True, "current_clip": "Dance"}
    _poll_updates(runtime)
    assert context.logs.count("ended") == 1

    context.animation_states["g-2"] = {"finished": False, "current_clip": "Dance"}
    _poll_updates(runtime)
    context.animation_states["g-2"] = {"finished": True, "current_clip": "Dance"}
    _poll_updates(runtime)
    assert context.logs.count("ended") == 2


def test_trigger_enter_and_exit_fire_on_edges(tmp_path):
    runtime, context, feed, info, opened, closed = make_runtime(
        tmp_path,
        [
            node("on_trigger_enter", "n1", {"ACTOR": "g-2"}),
            node("log", "n2", {"TEXT": "entered"}),
            node("on_trigger_exit", "n3", {"ACTOR": "g-2"}),
            node("log", "n4", {"TEXT": "exited"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n3", "then", "n4", "exec"),
        ],
        triggers=[{"actor": "g-2", "radius": 0.5, "name": "Zone"}],
    )
    context.bounds_values["g-2"] = {"min": [-1, -1, -1], "max": [1, 1, 1]}
    runtime.update()
    assert context.logs == ["entered"]

    runtime.update()
    assert context.logs == ["entered"]

    context.bounds_values["g-2"] = {"min": [10, 10, 10], "max": [11, 11, 11]}
    runtime.update()
    assert context.logs == ["entered", "exited"]
