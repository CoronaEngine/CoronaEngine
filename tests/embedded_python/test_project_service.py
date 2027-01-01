"""The project service orchestrates archive I/O and SDK calls; the engine is a fake here."""
import json
from pathlib import Path
from types import SimpleNamespace
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

import project_service  # noqa: E402
import signals  # noqa: E402
from archive import live  # noqa: E402
from archive.project import create_project  # noqa: E402
from errors import BridgeError  # noqa: E402

def _write_v2_world(root):
    create_project({"path": str(root), "name": "World"})
    manifest = json.loads((root / "project.json").read_text(encoding="utf-8"))
    scene_path = root / manifest["scenes"][0]["path"]
    state = {
        "schema": "corona.scene/1",
        "id": manifest["scenes"][0]["id"],
        "name": "World",
        "enabled": True,
        "simulation": False,
        "environment": {"sun_direction": [0, 1, 0]},
        "actors": [{
            "actor_guid": "g1", "name": "Box", "route": "",
            "import_flags": 0, "import_scale": 1.0,
            "geometry": {"position": [1, 2, 3], "rotation": [0, 0, 0], "scale": [1, 1, 1]},
            "visible": False, "material": {"overrides": [{"name": "*", "metallic": 0.5}]},
            "mechanics": {"body_type": "static"},
        }],
        "cameras": [
            {"id": "main", "position": [0, 1, -5], "forward": [0, 0, 1],
             "world_up": [0, 1, 0], "fov": 45.0},
            {"id": "second", "position": [3, 2, -8], "forward": [0, 0, 1],
             "world_up": [0, 1, 0], "fov": 35.0},
        ],
        "active_camera_id": "second",
    }
    scene_path.write_text(json.dumps(state, ensure_ascii=False, indent=2), encoding="utf-8")
    return root


class FakeActor:
    def __init__(self, engine, scene, handle):
        self.engine, self.scene, self.id = engine, scene, handle

    def set_matrix(self, matrix):
        self.engine.actors[self.id]["matrix"] = matrix

    @property
    def animation(self):
        return SimpleNamespace(load_status=self.engine.animations.get(self.id, "ready"))

    def play_animation(self, clip, blend):
        self.engine.animations_applied.append(("play", self.scene, self.id, clip, blend))

    def set_animation_loop(self, loop):
        self.engine.animations_applied.append(("loop", self.scene, self.id, loop))

    def set_animation_speed(self, speed):
        self.engine.animations_applied.append(("speed", self.scene, self.id, speed))


class FakeScene:
    def __init__(self, engine, name):
        self.engine = engine
        self.id = engine.allocate()
        self.name = name
        self.enabled, self.simulation_enabled = True, False
        self.actors, self.cameras = [], []
        self.active_camera = None
        self.environment = engine.environment_desc()
        self.has_authored_lighting = False
        engine.scenes[self.id] = self

    def destroy(self):
        del self.engine.scenes[self.id]

    def apply_lighting(self, environment, lighting):
        self.environment = environment | {"authored_lighting": lighting}
        self.has_authored_lighting = bool(lighting)

    def create_actors(self, descriptions):
        self.engine.calls.append(("create_actors", len(descriptions)))
        return [self.create_actor(desc) for desc in descriptions]

    def create_actor(self, desc):
        handle = self.engine.allocate()
        self.engine.actors[handle] = desc
        actor = FakeActor(self.engine, self.id, handle)
        actor.__dict__.update(desc)
        actor.model_path = desc.get("geometry", {}).get("model", "")
        actor.has_body = bool(desc.get("mechanics"))
        self.actors.append(actor)
        return actor

    def create_camera(self, desc):
        handle = self.engine.allocate()
        self.engine.cameras[handle] = desc
        def activate():
            self.active_camera = camera
        camera = SimpleNamespace(id=handle, pose=desc["pose"], view=desc.get("view", {}),
                                 projection=desc.get("projection", {}), vision={}, activate=activate)
        def apply_vision(settings, overrides):
            camera.vision_overrides = overrides
            camera.vision = settings | overrides
        camera.apply_vision = apply_vision
        self.cameras.append(camera)
        return camera


class FakeEngine:
    def __init__(self):
        self.calls = []
        self._reflection = {"read_consistent": self.read_consistent}
        self.scenes = {}
        self.next_id = 1
        self.actors = {}
        self.cameras = {}
        self.animations = {}
        self.animations_applied = []
        self.engine = self
        self.actor_desc = self.camera_desc = dict
        self.scene = SimpleNamespace(get=self.get_scene)
        self.texture = SimpleNamespace()

    def allocate(self):
        handle = self.next_id
        self.next_id += 1
        return handle

    def create_scene(self, name):
        return FakeScene(self, name)

    def get_scene(self, scene):
        if scene not in self.scenes:
            raise RuntimeError("unknown scene")
        return self.scenes[scene]

    def environment_desc(self):
        return {"sun_direction": [0, 1, 0], "sun_intensity": 200.0, "sky_intensity": 300.0}

    def read_consistent(self, project):
        self.calls.append("read")
        return project()


@pytest.fixture(autouse=True)
def reset_service():
    """The service keeps one project in module state; no test may inherit it."""
    project_service._project = None
    yield
    project_service._project = None


@pytest.fixture
def engine(monkeypatch):
    fake = FakeEngine()
    monkeypatch.setattr(project_service.native, "require", lambda: fake)
    # The real SDK smoke test exercises native descriptor construction.
    monkeypatch.setattr(project_service.live, "sdk_descriptor", lambda sdk, kind, data: kind | data)
    yield fake


@pytest.fixture
def project(tmp_path):
    root = tmp_path / "world"
    return _write_v2_world(root)


def test_open_builds_the_scene_and_returns_the_mapping(engine, project):
    opened = project_service.open_project(str(project))

    assert engine.scenes[opened["scene"]].name == "World"
    assert opened["name"] == "World"
    assert list(opened["actors"]) == ["g1"]
    assert [entry["id"] for entry in opened["cameras"]] == ["main", "second"]
    assert opened["active_camera"] == "second"
    assert engine.scenes[opened["scene"]].active_camera.id == opened["cameras"][1]["camera"]
    assert opened["diagnostics"] == []


def test_build_submits_one_ordered_batch_and_applies_matrices(engine, project):
    parsed = project_service._parse(project)
    actors = parsed["scene"]["actors"]
    matrix = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 4, 5, 6, 1]
    actors.append(dict(actors[0], actor_guid="g2", name="Second", transform={"matrix": matrix}))
    built = project_service._build(parsed)
    assert engine.calls == [("create_actors", 2)]
    assert list(built["actors"]) == ["g1", "g2"]
    assert engine.actors[built["actors"]["g1"]]["name"] == "Box"
    assert engine.actors[built["actors"]["g2"]]["matrix"] == matrix


def test_incomplete_batch_rolls_back_scene(engine, project, monkeypatch):
    monkeypatch.setattr(FakeScene, "create_actors", lambda self, descriptions: [])
    with pytest.raises(BridgeError, match="expected 1 actors") as raised:
        project_service.open_project(str(project))
    assert raised.value.code == "ACTOR_CREATE_FAILED"
    assert engine.scenes == {}


def test_open_twice_is_a_conflict(engine, project):
    project_service.open_project(str(project))

    with pytest.raises(BridgeError) as raised:
        project_service.open_project(str(project))

    assert raised.value.code == "CONFLICT"


def test_a_failed_build_leaves_no_scene_behind(engine, project, monkeypatch):
    def fail_create(self, desc):
        raise RuntimeError("boom")

    monkeypatch.setattr(FakeScene, "create_actor", fail_create)

    with pytest.raises(BridgeError) as raised:
        project_service.open_project(str(project))

    assert raised.value.code == "ACTOR_CREATE_FAILED"
    assert "Box" in str(raised.value)
    assert engine.scenes == {}


def test_renderer_overrides_survive_camera_creation(engine, project):
    parsed = project_service._parse(project)
    overrides = {"restir_settings": {"enabled": True}, "reblur_settings": {"blur_radius": 0},
                 "accumulation": True, "super_resolution": False, "frame_generation": True}
    settings = {"denoise": False, **overrides}
    parsed["scene"]["cameras"][0]["vision"] = settings
    built = project_service._build(parsed)
    assert built["world"].cameras[0].vision == settings
    assert built["world"].cameras[0].vision_overrides == overrides


def test_camera_failure_rolls_back_scene_and_actors(engine, project, monkeypatch):
    def fail_create(self, desc):
        assert self.actors
        raise RuntimeError("camera refused")

    monkeypatch.setattr(FakeScene, "create_camera", fail_create)
    with pytest.raises(BridgeError, match="camera refused") as raised:
        project_service.open_project(str(project))
    assert raised.value.code == "SERVICE_FAILED"
    assert engine.scenes == {}
    assert project_service.current() is None


def test_save_without_a_project_is_refused(engine):
    with pytest.raises(BridgeError) as raised:
        project_service.save_project()

    assert raised.value.code == "NO_ACTIVE_PROJECT"


def test_save_reads_properties_without_flushing(engine, project):
    project_service.open_project(str(project))
    engine.calls.clear()

    written = project_service.save_project()

    assert engine.calls == ["read"]
    assert Path(written["filepath"]).is_file()
    assert "g1" in Path(written["filepath"]).read_text(encoding="utf-8")


def test_failed_read_leaves_archive_untouched(engine, project, monkeypatch):
    def expired(project):
        raise RuntimeError("camera expired")

    project_service.open_project(str(project))
    manifest = json.loads((project / "project.json").read_text(encoding="utf-8"))
    path = project / manifest["scenes"][0]["path"]
    before = path.read_bytes()
    monkeypatch.setitem(engine._reflection, "read_consistent", expired)
    with pytest.raises(BridgeError) as raised:
        project_service.save_project()
    assert raised.value.code == "SERVICE_FAILED"
    assert path.read_bytes() == before


def test_close_destroys_the_scene(engine, project):
    opened = project_service.open_project(str(project))

    project_service.close_project()

    assert opened["scene"] not in engine.scenes
    assert project_service.current() is None


def test_a_missing_path_is_refused(engine, tmp_path):
    with pytest.raises(BridgeError) as raised:
        project_service.open_project(str(tmp_path / "missing"))

    assert raised.value.code == "PROJECT_OPEN_FAILED"


def test_import_builds_a_scene_from_a_read_only_snapshot(engine, tmp_path):
    mesh = tmp_path / "mesh.obj"
    mesh.write_bytes(b"x")
    snapshot = tmp_path / "scene.snapshot.json"
    snapshot.write_text(json.dumps({
        "schema_version": 1, "read_only": True, "archive_type": "read_only_snapshot",
        "source_path": str(tmp_path / "source.pbrt"),
        "scene": {
            "route": "scene.snapshot.json", "name": "Imported",
            "actors": [{
                "name": "Surface", "actor_guid": "external-1", "route": str(mesh),
                "transform": {"position": [0, 1, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1]},
                "visible": True, "material": {"overrides": []},
                "mechanics": {"body_type": "phantom"},
            }],
            "cameras": [],
            "environment": {"sun_direction": [0, 1, 0]},
        },
    }), encoding="utf-8")

    imported = project_service.import_scene(str(snapshot))

    assert imported["archive_type"] == "read_only_snapshot"
    assert engine.scenes[imported["scene"]].name == "Imported"
    created = engine.actors[list(imported["actors"].values())[0]]
    assert created["geometry"] == {"model": str(mesh)}
    assert created["mechanics"] == {"body": "phantom"}


def test_import_refuses_a_project_archive(engine, project):
    with pytest.raises(BridgeError) as raised:
        project_service.import_scene(str(project))

    assert raised.value.code == "INVALID_ARGUMENT"


@pytest.fixture
def imported_light(engine, tmp_path, monkeypatch):
    from archive import geometry_cache

    monkeypatch.setattr(geometry_cache, "cache_root", lambda: tmp_path / "geometry")
    path = tmp_path / "light.xml"
    path.write_text("""
        <scene version="3.0.0">
          <sensor type="perspective">
            <float name="near_clip" value="0.02"/>
            <float name="far_clip" value="8888"/>
          </sensor>
          <shape type="rectangle">
            <transform name="to_world">
              <matrix value="0 -3 0 7  2 0 0 8  0 0 1 9  0 0 0 1"/>
            </transform>
            <bsdf type="diffuse"/>
            <emitter type="area"><rgb name="radiance" value="11,11,11"/></emitter>
          </shape>
        </scene>
    """, encoding="utf-8")
    return project_service.import_scene(str(path))


def test_import_keeps_source_projection(engine, imported_light):
    camera = engine.cameras[imported_light["cameras"][0]["camera"]]
    assert camera.get("projection") == {"near_plane": 0.02, "far_plane": 8888.0, "mirrored": True}


def test_import_applies_column_major_light_matrix(engine, imported_light):
    actor = engine.actors[next(iter(imported_light["actors"].values()))]
    assert actor.get("matrix") == [0, 2, 0, 0, -3, 0, 0, 0, 0, 0, 1, 0, 7, 8, 9, 1]


def test_import_preserves_zero_specular(engine, imported_light):
    actor = engine.actors[next(iter(imported_light["actors"].values()))]
    assert actor["materials"][0].get("specular_factor") == 0.0


def test_import_keeps_preloaded_checker_mapping(engine, tmp_path, monkeypatch):
    from archive import geometry_cache

    monkeypatch.setattr(geometry_cache, "cache_root", lambda: tmp_path / "geometry")
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path))
    monkeypatch.setattr(engine.texture, "import", lambda path: 73, raising=False)
    source = tmp_path / "checker.xml"
    source.write_text("""
        <scene version="3.0.0">
          <shape type="rectangle">
            <bsdf type="diffuse">
              <texture name="reflectance" type="checkerboard">
                <transform name="to_uv"><scale x="20" y="80"/></transform>
              </texture>
            </bsdf>
          </shape>
        </scene>
    """, encoding="utf-8")
    imported = project_service.import_scene(str(source))
    actor = engine.actors[next(iter(imported["actors"].values()))]
    texture = actor["appearance"]["base_color"]["texture"]
    assert texture["resource_id"] == 73
    assert texture["uv"] == [20, 0, 0, 0, 80, 0, 0, 0, 1]
    assert texture["wrap"] == "repeat"
    assert texture["filter"] == "nearest"


def test_material_mapping_is_per_slot_even_with_a_shared_image():
    image = dict(kind="image", path="shared.pfm", encoding="linear",
                 uv=[1, 0, .25, 0, -1, 1, 0, 0, 1], wrap="mirror", filter="nearest")
    material = dict(base_color=dict(kind="multiply", a=image, b=[.1, .2, .3]),
                    normal=dict(image, wrap="clamp", filter="bilinear"))
    desc = live.appearance_desc({"material": {"principled": material}})
    texture = desc["base_color"]["texture"]
    assert texture == {key: value for key, value in image.items() if key != "kind"}
    assert desc["normal"] == dict(texture, wrap="clamp", filter="bilinear")


def test_import_does_not_add_daylight_to_area_lights(engine, imported_light):
    environment = engine.scenes[imported_light["scene"]].environment
    assert environment.get("sun_intensity") == 0.0
    assert environment.get("sky_intensity") == 0.0


@pytest.mark.parametrize("filename", ["envmap.pfm", "envmap.exr"])
def test_import_forwards_rotated_environment_map(engine, tmp_path, filename):
    texture = tmp_path / "textures" / filename
    texture.parent.mkdir()
    texture.touch()  # The fake SDK receives the path, not decoded pixels.
    source = tmp_path / "scene.xml"
    source.write_text(f"""
        <scene version="3.0.0">
          <emitter type="envmap">
            <transform name="to_world">
              <matrix value="0 0 1 0  0 1 0 0  -1 0 0 0  0 0 0 1"/>
            </transform>
            <string name="filename" value="textures/{filename}"/>
            <float name="scale" value="2.5"/>
          </emitter>
        </scene>
    """, encoding="utf-8")
    imported = project_service.import_scene(str(source))
    environment = engine.scenes[imported["scene"]].environment
    lighting = environment["authored_lighting"]
    assert lighting["directionals"] == []
    layer, = lighting["environments"]
    assert layer["matrix"] == [0, 0, 1, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 0, 1]
    assert layer["projection"] == "latlong"
    assert layer["convention"] == "mitsuba"
    assert layer["color"]["kind"] == "multiply"
    assert layer["color"]["b"] == 2.5
    image = layer["color"]["a"]
    assert image["kind"] == "image"
    assert image["path"] == str(texture.resolve())
    assert image["encoding"] == "linear"


def test_import_forwards_constant_and_directional_lights(engine, tmp_path):
    source = tmp_path / "scene.xml"
    source.write_text("""
        <scene version="3.0.0">
          <emitter type="constant"><rgb name="radiance" value="0.3,0.3,0.3"/></emitter>
          <emitter type="directional">
            <vector name="direction" x="3" y="0" z="-4"/>
            <rgb name="irradiance" value="10,10,10"/>
          </emitter>
        </scene>
    """, encoding="utf-8")
    imported = project_service.import_scene(str(source))
    lighting = engine.scenes[imported["scene"]].environment["authored_lighting"]
    assert lighting["environments"][0]["color"] == [0.3, 0.3, 0.3]
    assert lighting["directionals"] == [{"color": [10, 10, 10], "direction": [0.6, 0, -0.8]}]


def test_project_projection_and_explicit_intensities_take_precedence():
    projection = {"mirrored": False, "near_plane": 0.3, "far_plane": 500.0}
    assert live.camera_desc({"projection": projection, "projection_x_sign": -1})["projection"] == projection
    environment = {"sun_intensity": 5, "sky_intensity": 7, "authored_lighting": {},
                   "sun_enabled": False}
    assert live.environment_desc({"environment": environment}) == {"sun_intensity": 5, "sky_intensity": 7}


def test_environment_edits_preserve_physics_and_roundtrip_through_project(engine, project):
    scene = project_service.open_project(str(project))["scene"]
    world = engine.scenes[scene]
    physics = {"gravity": [1, -8, 2], "floor_y": 2, "floor_restitution": 0.25, "fixed_dt": 0.01}
    world.environment.update(physics)
    lighting = {"sun_direction": [0.6, 0.8, 0], "sun_intensity": 117.5, "sky_intensity": 0}
    world.environment.update(lighting)
    project_service.save_project()
    project_service.close_project()
    reopened = project_service.open_project(str(project))["scene"]
    assert lighting.items() <= engine.scenes[reopened].environment.items()
    assert physics.items() <= engine.scenes[reopened].environment.items()


def test_actor_animation_default_roundtrips_through_save(engine, project):
    from archive.parser import parse_archive

    opened = project_service.open_project(str(project))
    scene = opened["scene"]
    saved = signals.dispatch("project.actor_animation_set", {
        "scene": scene, "actor_guid": "g1", "clip": "Idle", "loop": False, "speed": 1.5,
    })
    assert saved == {"clip": "Idle", "loop": False, "speed": 1.5}
    assert signals.dispatch("project.actor_animation_get", {
        "scene": scene, "actor_guid": "g1",
    }) == saved

    project_service.save_project()
    actor = parse_archive(str(project))["scene"]["actors"][0]
    assert actor["animation"] == {"clip": "Idle", "loop": False, "speed": 1.5}


def test_poll_animations_applies_ready_defaults_once(engine):
    engine.animations[7] = "loading"
    project_service._project = {
        "pending_animations": [{
            "actor": FakeActor(engine, 3, 7), "guid": "g1",
            "clip": "Idle", "loop": False, "speed": 1.25,
        }]
    }
    project_service.poll_animations()
    assert engine.animations_applied == []
    assert project_service._project["pending_animations"]

    engine.animations[7] = "ready"
    project_service.poll_animations()
    assert engine.animations_applied == [
        ("play", 3, 7, "Idle", 0.2),
        ("loop", 3, 7, False),
        ("speed", 3, 7, 1.25),
    ]
    assert "pending_animations" not in project_service._project


@pytest.mark.parametrize("simulation", [False, True])
def test_open_schedules_the_authored_default_animation(engine, project, simulation):
    manifest = json.loads((project / "project.json").read_text(encoding="utf-8"))
    scene_path = project / manifest["scenes"][0]["path"]
    scene = json.loads(scene_path.read_text(encoding="utf-8"))
    scene["simulation"] = simulation
    scene["actors"][0]["route"] = "assets/objects/Models/x/wolf.fbx"
    scene["actors"][0]["animation"] = {"clip": "Idle", "loop": False, "speed": 1.5}
    scene_path.write_text(json.dumps(scene), encoding="utf-8")

    opened = project_service.open_project(str(project))
    pending = project_service._project["pending_animations"]
    assert pending[0]["actor"].id == opened["actors"]["g1"]
    assert pending == [{
        "actor": engine.scenes[opened["scene"]].actors[0], "guid": "g1",
        "clip": "Idle", "loop": False, "speed": 1.5,
    }]
    project_service.poll_animations()
    assert engine.animations_applied[0] == ("play", opened["scene"], opened["actors"]["g1"], "Idle", 0.2)
    assert engine.scenes[opened["scene"]].simulation_enabled is simulation


def test_signals_route_to_the_service(engine, project):
    with pytest.raises(BridgeError) as raised:
        signals.dispatch("project.save")
    assert raised.value.code == "NO_ACTIVE_PROJECT"

    opened = signals.dispatch("project.open", {"path": str(project)})
    assert opened["name"] == "World"

    with pytest.raises(BridgeError) as unknown:
        signals.dispatch("project.nope")
    assert unknown.value.code == "INVALID_ARGUMENT"


def test_cli_project_path_is_only_consumed_once_on_startup(monkeypatch):
    monkeypatch.setattr(project_service, "_project", None)
    monkeypatch.setenv("CORONA_CLI_PROJECT", "D:/test project")
    assert project_service._startup_project({}) is None
    assert project_service._startup_project({"startup": True}) == {"startupPath": "D:/test project"}
    assert project_service._startup_project({"startup": True}) is None


def test_the_registered_signal_names_are_stable():
    # Import the same editor services as host.bootstrap so the
    # expected set does not depend on which test file pytest collected first.
    import blueprint_service  # noqa: F401
    import ui_service  # noqa: F401
    import editor_scene  # noqa: F401
    import editor_chat  # noqa: F401
    import editor_package  # noqa: F401

    editor_names = {
        "editor.chat", "editor.package", "editor.mcp",
        "project.close", "project.create", "project.current", "project.import",
        "project.open", "project.recent", "project.save",
        "project.actor_animation_get", "project.actor_animation_set",
        "blueprint.catalog", "blueprint.delete", "blueprint.get", "blueprint.list", "blueprint.render",
        "editor.scene_commit", "editor.scene_history", "editor.lease", "editor.commit", "editor.undo", "editor.redo",
        "editor.session", "editor.record", "editor.recent", "blueprint.save", "ui.load", "ui.render", "ui.save",
    }
    names = set(signals.names())
    # 游戏模式的三个名字只在 GameRuntime.start() 里注册，测试顺序不同会改变全集；
    # 这里钉住编辑器自己的名字，并拒绝任何未登记的新名字。
    assert editor_names <= names
    assert names - editor_names <= {"game.info", "game.quit", "game.menu", "game.restart", "game.save", "game.load"}


def test_default_animation_respects_live_actor_lease(engine, project):
    opened = project_service.open_project(str(project))
    scene = opened["scene"]
    session = signals.dispatch("editor.session", {"scene": scene})
    args = {"session": session, "action": "begin", "domain": "scene",
            "target": {"documentId": scene, "objectId": opened["actors"]["g1"], "property": "animation"}}
    update = {"scene": scene, "actor_guid": "g1", "clip": "Idle"}
    with signals.operation_scope(signals.OperationOrigin("first")):
        key = signals.dispatch("editor.lease", args)["leaseId"]
    with signals.operation_scope(signals.OperationOrigin("other")):
        for payload in (update, dict(update, leaseId=key)):
            with pytest.raises(BridgeError) as error:
                signals.dispatch("project.actor_animation_set", payload)
            assert error.value.code == "CONFLICT"
    with signals.operation_scope(signals.OperationOrigin("first")):
        assert signals.dispatch("project.actor_animation_set", dict(update, leaseId=key))["clip"] == "Idle"
        signals.dispatch("editor.lease", {"session": session, "action": "end", "leaseId": key})
