"""The game signal drain must not pull in editor-only Python services."""
import builtins
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import host.bootstrap as bootstrap  # noqa: E402
import signals  # noqa: E402


def test_game_signal_drain_does_not_import_blueprint_service(monkeypatch):
    monkeypatch.setattr(bootstrap, "_game_runtime", object())
    settled = []
    monkeypatch.setattr(bootstrap.native, "signal_take", lambda: (7, "game.info", ""))
    monkeypatch.setattr(
        bootstrap.native, "signal_settle",
        lambda request_id, ok, payload: settled.append((request_id, ok, payload)))
    def dispatch(name, payload):
        assert name == "game.info"
        assert payload == {}
        return {"state": "playing"}

    monkeypatch.setattr(signals, "dispatch", dispatch)

    real_import = builtins.__import__

    def guarded_import(name, *args, **kwargs):
        if name in ("blueprint_service", "ui_service"):
            raise AssertionError(f"Player Runtime must not import {name}")
        return real_import(name, *args, **kwargs)

    monkeypatch.setattr(builtins, "__import__", guarded_import)
    bootstrap._drain_signals()
    assert len(settled) == 1
    assert settled[0][:2] == (7, True)
    assert json.loads(settled[0][2]) == {"state": "playing"}
