"""WolfDemo: a small playable showcase project and packaging fixture."""
import hashlib
import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEMO = ROOT / "tests/fixtures/wolf_demo"
sys.path.insert(0, str(ROOT / "embedded_python"))


def test_project_and_scene_are_consistent():
    project = json.loads((DEMO / "project.json").read_text(encoding="utf-8"))
    assert project["schema"] == "corona.project/1"
    scene_path = DEMO / "scenes/main.scene.json"
    scene = json.loads(scene_path.read_text(encoding="utf-8"))
    assert scene["id"] == project["startup_scene"]
    assert scene["simulation"] is True
    guids = {actor["actor_guid"] for actor in scene["actors"]}
    game = json.loads((DEMO / "game.json").read_text(encoding="utf-8"))
    assert game["player"] in guids
    assert all(trigger["actor"] in guids for trigger in game["triggers"])
    for actor in scene["actors"]:
        if actor["actor_guid"] in {game["player"], *[t["actor"] for t in game["triggers"]]}:
            assert actor.get("mechanics", {}).get("body_type")


def test_all_gameplay_is_reproducible_from_editor_blueprints(monkeypatch):
    import blueprint_sdk
    import blueprint_service

    blueprint_sdk.install(monkeypatch)
    folder = DEMO / "blueprints"
    graphs = sorted(folder.glob("*.json"))
    assert {p.stem for p in graphs} == {p.stem for p in folder.glob("*.py")}
    for path in graphs:
        document = json.loads(path.read_text(encoding="utf-8"))
        args = blueprint_service._validate_save(document)
        generated = blueprint_service._generate(*args)
        module = path.with_suffix(".py")
        assert generated == module.read_text(encoding="utf-8")
        assert document["python"] == {
            "file": module.name, "sha256": hashlib.sha256(module.read_bytes()).hexdigest()}


def test_blueprint_module_matches_document_and_handlers():
    document = json.loads((DEMO / "blueprints/bp-demo-000001.json").read_text(encoding="utf-8"))
    module_path = DEMO / "blueprints" / document["python"]["file"]
    digest = hashlib.sha256(module_path.read_bytes()).hexdigest()
    assert digest == document["python"]["sha256"]

    spec = importlib.util.spec_from_file_location("wolf_demo_blueprint", module_path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    for kind in ("start", "asset_ready", "trigger_enter", "trigger_exit", "interact"):
        assert module.HANDLERS[kind], kind


def _run_demo(tmp_path):
    """Use real session, controller, scripts and game.json with a deterministic scene."""
    from types import SimpleNamespace
    from blueprint_fakes import Vec3
    from blueprint_runtime import BlueprintContext
    from game_runtime import GameRuntime

    actors = {}
    triggers = {}
    inputs = []
    now = 0.0

    def open_project(path):
        actors.clear()
        scene = json.loads((Path(path) / "scenes/main.scene.json").read_text(encoding="utf-8"))
        for row in scene["actors"]:
            guid = row["actor_guid"]
            actors[guid] = SimpleNamespace(
                id=guid, guid=guid, name=row["name"], visible=row["visible"],
                position=Vec3(*row["geometry"]["position"]),
                move_state=SimpleNamespace(valid=False, in_flight=False),
                move=lambda motion, key=guid: setattr(actors[key], 'motion', motion),
            )
        return {"scene": scene["id"]}

    def create_trigger(target, radius, name):
        triggers[target] = SimpleNamespace(radius=radius, name=name, inside=False)
        return target

    def poll_triggers(observer):
        import math
        for target, trigger in triggers.items():
            inside = math.dist(actors[observer].position, actors[target].position) <= trigger.radius
            if trigger.inside != inside:
                trigger.inside = inside
                yield SimpleNamespace(target=target, name=trigger.name, entered=inside)

    scene = SimpleNamespace(actor_by_guid=actors.get, cameras=[], create_trigger=create_trigger,
                            destroy_trigger=triggers.pop, poll_triggers=poll_triggers,
                            poll_actor_events=lambda: [])
    runtime = GameRuntime(
        open_project=open_project, close_project=lambda: None,
        context_factory=lambda _: BlueprintContext(
            scene, sdk=SimpleNamespace(vec3=Vec3, move_input=SimpleNamespace),
            on_game_state=runtime._set_game_state, on_hud=runtime._set_hud,
            on_broadcast=runtime._broadcast),
        clock=lambda: now, take_input=lambda: inputs, set_input_mode=lambda mode: None,
        user_data_dir=tmp_path, watch_blueprints=False)
    result = runtime.start(DEMO)
    assert not result["error"] and result["modules"] == 2
    assert len(triggers) == 4

    def step(location=None, key=None, dt=0.05, events=()):
        nonlocal now
        if location is not None:
            pos = actors[location].position if isinstance(location, str) else location
            runtime.controller.restore(dict(x=pos[0], y=pos[1], z=pos[2], yaw=0, pitch=0))
        if key:
            inputs.extend([{"kind": kind, "code": key} for kind in ("keyDown", "keyUp")])
        inputs.extend(events)
        now += dt
        runtime.update()
        inputs.clear()

    return runtime, actors, step


def test_wolf_quest_replay_and_save(tmp_path, caplog):
    game, actors, step = _run_demo(tmp_path)
    step()
    assert game.target is None and game.hud["星晶"] == "0"
    step((0, 0, 16), "KeyW")
    step(key="KeyE")
    assert game.state == "playing" and "还差 3" in game.hud["提示"]
    step("g-shard-2")
    assert actors["g-shard-2"].position.y < 0 and game.target is None
    step((0, 0, 0))
    step((6, 0, 5))
    assert game.hud["星晶"] == "1"
    assert game.save()["saved"]
    step("g-shard-0")
    assert game.hud["星晶"] == "2"
    assert game.load()["loaded"]
    step()
    assert actors["g-shard-0"].position.y == 0 and actors["g-shard-2"].position.y < 0
    assert game.hud["星晶"] == "1" and len(json.loads(game.hud["地图"])) == 3
    step("g-shard-0")
    step("g-shard-1")
    assert game.hud["星晶"] == "3" and game.state == "playing"
    step((0, 0, 16))
    step(key="KeyE")
    assert game.state == "won" and game.paused
    game.restart()
    assert game.state == "playing" and not game.paused
    assert game.hud["星晶"] == "0" and game.hud["倒计时"] == "60"
    assert all(actors[f"g-shard-{i}"].position.y == 0 for i in range(3))
    game.stop()
    assert "blueprint.error" not in caplog.text


def test_wolf_timeout_pause_and_debug(tmp_path):
    game, _, step = _run_demo(tmp_path)
    step(key="KeyG")
    assert game.hud["调试"] == "1"
    for _ in range(30):
        step()
    assert game.hud["倒计时"] == "60"
    step(key="KeyW")
    for _ in range(24):
        step()
    assert game.hud["倒计时"] == "59"
    step(key="Escape")
    for _ in range(50):
        step()
    assert game.paused and game.hud["倒计时"] == "59"
    game.menu({"open": False})
    for _ in range(1201):
        step()
    assert game.state == "lost" and game.paused and game.hud["倒计时"] == "0"
    game.stop()


def test_exported_demo_contains_scripts_and_meshes(tmp_path):
    from build_tools import export_game

    export_game._validate_project(DEMO)
    package = tmp_path / "game"
    export_game._copy_project(DEMO, package)
    scene = json.loads((package / "scenes/main.scene.json").read_text(encoding="utf-8"))
    for row in scene["actors"]:
        assert (package / row["route"]).is_file()
    assert (package / "assets/grove.mtl").is_file()
    assert (package / "blueprints/bp-demo-000002.py").is_file()
    assert not (package / "blueprints/quest.py").exists()
    assert (package / "ui/index.html").is_file()
    assert not list(package.rglob("*.pyc"))


def test_interactables_are_opt_in(tmp_path):
    import pytest
    from game_controller import load_game_config

    path = tmp_path / "game.json"
    path.write_text('{"player":"p"}')
    assert "interactables" not in load_game_config(tmp_path)
    path.write_text('{"player":"p","interactables":[]}')
    assert load_game_config(tmp_path)["interactables"] == []
    path.write_text('{"player":"p","interactables":"elder"}')
    with pytest.raises(ValueError, match="interactables"):
        load_game_config(tmp_path)


def test_wolf_navigation_mouse_keyboard_and_recovery(tmp_path):
    game, _, step = _run_demo(tmp_path)
    step(key="KeyM")
    assert game.input.mouse.mode == "absolute" and game.hud["展开"] == "1"
    # Map is a centered square of 74% of the shortest window dimension.
    game.apply_event(dict(kind="mouse", event="down", button="left", x=800 + 6 * 740 / 26,
                          y=500 + 4 * 740 / 26, viewport_width=1600, viewport_height=1000))
    assert game.input.mouse.mode == "relative" and game.hud["追踪"] == "2"
    assert game.save()["saved"]
    step(key="Digit1")
    assert game.hud["追踪"] == "0"
    assert game.load()["loaded"]
    step()
    assert game.hud["追踪"] == "2"
    step("g-shard-2")
    assert game.hud["追踪"] == "-1" and "东坡" in game.hud["拾取"]
    step(key="Digit3")
    assert game.hud["追踪"] == "-1"
    step(key="KeyM")
    game.apply_event(dict(kind="mouse", event="down", button="right"))
    assert game.hud["展开"] == "0" and game.input.mouse.mode == "relative"
    step(key="KeyM")
    step(key="Escape")
    assert game.paused and game.input.mouse.mode == "relative"
    game.menu({"open": False})
    step(key="KeyG")
    game.apply_event(dict(kind="keyDown", code="KeyZ", scancode="W", modifier_mask=1))
    step()
    assert "KeyZ" in game.hud["输入"] and "W" in game.hud["输入"]
    game.stop()


def test_map_wheel_and_focus_loss(tmp_path):
    game, _, step = _run_demo(tmp_path)
    step(key="KeyM")
    wheel = dict(kind="mouse", event="wheel", dy=-1)
    step(events=[wheel])
    assert game.hud["追踪"] == "0" and game.hud["展开"] == "1"
    step("g-shard-0")
    step(events=[wheel])
    assert game.hud["追踪"] == "1"
    step(events=[dict(kind="reset")])
    assert game.input.mouse.mode == "relative" and game.hud["展开"] == "0"
    step(key="Digit0")
    assert game.hud["追踪"] == "-1"
    for _ in range(36):
        step()
    assert not game.hud["拾取"]
    game.stop()


def test_wolf_faces_camera_on_same_move_and_ignores_map_motion(tmp_path):
    import math
    import pytest
    game, actors, step = _run_demo(tmp_path)
    wolf = actors["g-wolf-player-0001"]

    def heading():
        assert wolf.motion.turn
        return math.remainder(wolf.motion.facing + math.pi, math.tau)

    assert game.input.mouse.mode == "relative"
    step(events=[dict(kind="mouse", event="move", x=10, y=20, dx=100, dy=0)])
    assert heading() == pytest.approx(0.25) == game.controller.yaw
    step(events=[dict(kind="mouse", event="move", x=900, y=500, dx=0, dy=100),
                 dict(kind="keyDown", code="KeyS")])
    assert game.controller.pitch == pytest.approx(-0.59)
    assert heading() == pytest.approx(0.25)
    assert wolf.motion.velocity.z < 0
    step(key="KeyM")
    step(events=[dict(kind="mouse", event="move", dx=400),
                 dict(kind="mouse", event="down", button="right")])
    assert game.input.mouse.mode == "relative"
    assert game.controller.yaw == pytest.approx(0.25)
    step(events=[dict(kind="mouse", event="move", dx=-200)])
    assert heading() == pytest.approx(-0.25)
    assert game.controller.yaw == pytest.approx(-0.25)
    game.stop()


def test_wolf_graph_drives_locomotion_after_asset_ready(tmp_path):
    game, actors, step = _run_demo(tmp_path)
    guid = "g-wolf-player-0001"
    wolf = actors[guid]
    clips = []
    wolf.play_animation = lambda clip, blend: clips.append(clip)
    wolf.set_animation_loop = lambda loop: None
    game.runtime.asset_ready({"target": guid})
    step(events=[dict(kind="keyDown", code="KeyW")])
    step()
    step(events=[dict(kind="keyDown", code="ShiftLeft", modifier_mask=2)])
    step(events=[dict(kind="keyUp", code="KeyW")])
    assert [clip.split("|")[-1] for clip in clips] == [
        "Wolf_Idle_", "Wolf_Walk_cycle_", "Wolf_Run_Cycle_", "Wolf_Idle_"]
    game.stop()
