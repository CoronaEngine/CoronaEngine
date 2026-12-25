"""In-process editor Play: hand the open project to a GameRuntime and restore it on stop."""
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import game_runtime  # noqa: E402
import play_session  # noqa: E402
import signals  # noqa: E402
from errors import BridgeError  # noqa: E402


class FakeProject:
    def __init__(self, path, open_=True):
        self.path = path
        self.is_open = open_
        self.calls = []

    def current(self):
        if not self.is_open:
            return None
        return {"project_path": self.path, "scene": 1, "active_camera": 0}

    def save(self, **_kwargs):
        self.calls.append("save")
        return {"ok": True}

    def close(self):
        self.calls.append("close")
        self.is_open = False

    def open(self, path):
        self.calls.append(("open", path))
        self.is_open = True
        return {"project_path": path, "scene": 2}


class FakeGame:
    def __init__(self, project, *, start_error=None, raise_on_start=None):
        self.project = project
        self.start_error = start_error
        self.raise_on_start = raise_on_start
        self.calls = []
        self.error = None
        self.ui_modes = []
        self.updates = 0
        self.scene = None

    def prepare(self, path):
        self.calls.append(("prepare", path))

    def start(self, path):
        self.calls.append(("start", path))
        self.project.open(path)
        if self.raise_on_start is not None:
            raise self.raise_on_start
        if self.start_error:
            self.error = self.start_error
            return self.info()
        self.scene = 2
        return self.info()

    def set_ui_mode(self, ui):
        self.ui_modes.append(ui)
        self.calls.append(("ui", ui))

    def update(self):
        self.updates += 1

    def stop(self):
        self.calls.append("stop")

    def info(self):
        return {"project": self.project.path, "scene": self.scene, "modules": 1,
                "error": self.error, "state": "playing"}


def make_session(project, games, input_modes):
    def factory():
        game = FakeGame(project)
        games.append(game)
        return game

    return play_session.PlaySession(
        current_project=project.current, save_project=project.save,
        close_project=project.close, open_project=project.open,
        game_factory=factory, set_input_mode=input_modes.append)


def step(session, frames=16):
    for _ in range(frames):
        session.update()


def test_enter_saves_closes_the_editor_project_and_starts_the_game_next_frame(tmp_path):
    project = FakeProject(str(tmp_path))
    games = []
    modes = []
    session = make_session(project, games, modes)

    state = session.enter()

    assert state["active"] is True
    assert state["state"] == "starting"
    assert games == []
    assert project.calls == ["save", "close"]

    step(session)

    state = session.info()
    assert state["active"] is True
    assert state["state"] == "playing"
    assert state["scene"] == 2
    assert project.calls == ["save", "close", ("open", str(tmp_path))]
    game = games[0]
    assert game.calls[:2] == [("prepare", str(tmp_path)), ("start", str(tmp_path))]
    assert game.ui_modes == [False]
    assert modes == []
    before = game.updates
    session.update()
    assert game.updates == before + 1


def test_enter_without_a_project_is_refused_before_saving(tmp_path):
    project = FakeProject(str(tmp_path), open_=False)
    games = []
    session = make_session(project, games, [])

    with pytest.raises(BridgeError) as caught:
        session.enter()

    assert caught.value.code == "NO_ACTIVE_PROJECT"
    assert project.calls == []
    assert games == []
    assert session.info()["active"] is False


def test_exit_stops_the_game_and_reopens_the_editor_project(tmp_path):
    project = FakeProject(str(tmp_path))
    games = []
    modes = []
    session = make_session(project, games, modes)
    session.enter()
    step(session)
    project.calls.clear()
    game = games[0]

    state = session.exit()

    assert state["active"] is True
    assert state["state"] == "stopping"
    assert game.calls[-1] == "stop"
    assert modes == [game_runtime.UI]
    assert project.calls == ["close"]

    step(session)

    state = session.info()
    assert state["active"] is False
    assert project.calls == ["close", ("open", str(tmp_path))]
    assert project.current()["scene"] == 1


def test_a_failed_game_start_restores_the_editor_project(tmp_path):
    project = FakeProject(str(tmp_path))
    games = []
    modes = []
    session = play_session.PlaySession(
        current_project=project.current, save_project=project.save,
        close_project=project.close, open_project=project.open,
        game_factory=lambda: games.append(FakeGame(project, start_error="boom")) or games[-1],
        set_input_mode=modes.append)

    session.enter()
    step(session)
    assert session.info()["active"] is True
    assert session.info()["state"] == "restoring"
    assert "boom" in (session.info()["error"] or "")
    step(session)

    assert session.info()["active"] is False
    assert project.current() is not None
    assert modes[-1] == game_runtime.UI


def test_shutdown_stops_the_game_without_reopening_the_project(tmp_path):
    project = FakeProject(str(tmp_path))
    games = []
    modes = []
    session = make_session(project, games, modes)
    session.enter()
    step(session)
    project.calls.clear()

    session.shutdown()

    assert session.info()["active"] is False
    assert games[0].calls[-1] == "stop"
    assert project.calls == ["close"]
    assert modes == [game_runtime.UI]


def test_signals_drive_enter_and_exit(tmp_path):
    project = FakeProject(str(tmp_path))
    games = []
    modes = []
    session = make_session(project, games, modes)
    saved = dict(signals._handlers)
    try:
        session.register()
        assert signals.dispatch("editor.play", {})["active"] is True
        assert signals.dispatch("editor.play_state", {})["active"] is True
        step(session)
        stopping = signals.dispatch("editor.stop", {})
        assert stopping["active"] is True
        step(session)
        assert signals.dispatch("editor.play_state", {})["active"] is False
    finally:
        signals._handlers.clear()
        signals._handlers.update(saved)
