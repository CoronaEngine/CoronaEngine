"""The editor loop switches between the editor and an in-process Play session."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import host.bootstrap as bootstrap  # noqa: E402


class FakeEditor:
    updates = 0
    shutdowns = 0

    @staticmethod
    def update_runtime():
        FakeEditor.updates += 1

    @staticmethod
    def shutdown_runtime():
        FakeEditor.shutdowns += 1
        return {"runtime_state": "stopped"}


class FakePlay:
    active = False
    updates = 0
    shutdowns = 0

    def update(self):
        FakePlay.updates += 1

    def shutdown(self):
        FakePlay.shutdowns += 1


def test_the_loop_runs_the_play_session_only_while_active(monkeypatch):
    FakeEditor.updates = FakeEditor.shutdowns = 0
    FakePlay.updates = FakePlay.shutdowns = 0
    play = FakePlay()
    monkeypatch.setattr(bootstrap, "_play", play)
    monkeypatch.setattr(bootstrap, "editor", FakeEditor)

    bootstrap._EditorSession.update_runtime()
    assert (FakeEditor.updates, FakePlay.updates) == (1, 0)

    play.active = True
    bootstrap._EditorSession.update_runtime()
    assert (FakeEditor.updates, FakePlay.updates) == (1, 1)

    play.active = False
    bootstrap._EditorSession.update_runtime()
    assert (FakeEditor.updates, FakePlay.updates) == (2, 1)


def test_shutdown_stops_play_before_the_editor(monkeypatch):
    FakeEditor.shutdowns = 0
    FakePlay.shutdowns = 0
    play = FakePlay()
    monkeypatch.setattr(bootstrap, "_play", play)
    monkeypatch.setattr(bootstrap, "editor", FakeEditor)

    assert bootstrap._EditorSession.shutdown_runtime() == {"runtime_state": "stopped"}
    assert FakePlay.shutdowns == 1
    assert FakeEditor.shutdowns == 1


def test_expired_play_scene_is_ignored_only_during_host_shutdown(monkeypatch):
    from types import SimpleNamespace
    import pytest

    def expired():
        raise ReferenceError("expired object")

    state = SimpleNamespace(should_exit=False)
    host = SimpleNamespace(engine=SimpleNamespace(state=lambda: state))
    monkeypatch.setattr(bootstrap.native, "require", lambda: host)
    monkeypatch.setattr(bootstrap, "_play", SimpleNamespace(active=True, update=expired))
    with pytest.raises(ReferenceError, match="expired object"):
        bootstrap._EditorSession.update_runtime()
    state.should_exit = True
    bootstrap._EditorSession.update_runtime()
