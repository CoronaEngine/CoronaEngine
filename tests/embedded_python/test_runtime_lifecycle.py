"""The host lifecycle is a small state machine; these pin its contract.

Transitions are idempotent, shutdown is terminal and its snapshot is reusable, and a frame
after shutdown stops instead of ticking. There is no service registry any more: the class owns
state, not dispatch.
"""
from pathlib import Path
import sys
from unittest.mock import Mock

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

from host.lifecycle import CoronaEditor  # noqa: E402

_STATE = ("_runtime_state", "_shutdown_requested", "_runtime_initialized",
          "_runtime_started", "_shutdown_snapshot", "_last_runtime_warning",
          "_runtime_watchdog_error_logged", "_runtime_watchdog_file")


@pytest.fixture
def host():
    """A fresh host: class state is a singleton, so each test saves and restores it."""
    saved_state = {name: getattr(CoronaEditor, name) for name in _STATE}
    CoronaEditor._runtime_state = "created"
    CoronaEditor._shutdown_requested = False
    CoronaEditor._runtime_initialized = False
    CoronaEditor._runtime_started = False
    CoronaEditor._shutdown_snapshot = None
    CoronaEditor._runtime_watchdog_error_logged = False
    CoronaEditor._runtime_watchdog_file = None
    yield CoronaEditor
    for name, value in saved_state.items():
        setattr(CoronaEditor, name, value)


def test_initialize_is_idempotent(host):
    assert host.initialize_runtime() is True
    assert host.initialize_runtime() is True

    assert host._runtime_state == "initialized"
    assert host._runtime_initialized is True


def test_initialize_after_shutdown_is_refused(host):
    host.request_shutdown()

    assert host.initialize_runtime() is False


def test_start_records_running(host):
    assert host.start_runtime() is True

    assert host._runtime_state == "running"
    assert host._runtime_started is True


@pytest.mark.parametrize("already_enabled", [False, True])
def test_windows_watchdog_only_manages_the_hang_timer(host, tmp_path, monkeypatch, already_enabled):
    # Isolate the process-wide hooks from pytest's own fault handler.
    faults = Mock()
    faults.is_enabled.return_value = already_enabled
    monkeypatch.setitem(sys.modules, "faulthandler", faults)
    monkeypatch.setattr(sys, "platform", "win32")
    monkeypatch.setattr(sys, "executable", str(tmp_path / "corona_engine.exe"))

    host.start_runtime()
    assert host.update_runtime()
    output = host._runtime_watchdog_file
    assert output is not None and not output.closed
    faults.dump_traceback_later.assert_called_once()
    assert faults.method_calls[-1][0] == "cancel_dump_traceback_later"
    host.shutdown_runtime()
    assert output.closed
    faults.enable.assert_not_called()
    faults.disable.assert_not_called()


def test_shutdown_is_terminal_and_reuses_its_snapshot(host):
    host.start_runtime()

    first = host.shutdown_runtime()
    second = host.shutdown_runtime()

    assert first["runtime_state"] == "stopped"
    assert second is first
    assert host.start_runtime() is False
    assert host.initialize_runtime() is False


def test_a_frame_after_shutdown_stops_instead_of_ticking(host):
    assert host.update_runtime() is False

    host.start_runtime()
    assert host.update_runtime() is True

    host.request_shutdown()
    assert host.update_runtime() is False


def test_checkpoint_refuses_after_shutdown(host):
    host.request_shutdown()

    with pytest.raises(RuntimeError):
        host.checkpoint()


def test_lifecycle_transitions_are_logged_as_events(host, caplog):
    with caplog.at_level("INFO"):
        host.initialize_runtime()
        host.start_runtime()
        host.shutdown_runtime()

    for state in ("initializing", "initialized", "running", "stopping", "stopped"):
        assert f"event=runtime.lifecycle.state state={state}" in caplog.text, state
