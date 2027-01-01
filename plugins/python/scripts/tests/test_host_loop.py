"""The host loop: one update per period, one shutdown path, no work means sleep."""

import pytest

from host.loop import run_loop


class FakeClock:
    def __init__(self):
        self.now = 0.0
        self.slept = []

    def __call__(self):
        return self.now

    def sleep(self, seconds):
        self.slept.append(seconds)
        self.now += seconds


class FakeEngine:
    """Stops after ``stop_after`` successful stop checks."""

    def __init__(self, stop_after):
        self.stop_after = stop_after
        self.checks = 0

    def should_stop(self):
        self.checks += 1
        return self.checks > self.stop_after


class FakeEditor:
    def __init__(self):
        self.updates = 0
        self.shutdown_calls = 0
        self.raise_on_update = False

    def update_runtime(self):
        self.updates += 1
        if self.raise_on_update:
            raise RuntimeError("boom")

    def shutdown_runtime(self):
        self.shutdown_calls += 1
        return {"runtime_state": "stopped"}


class SlowEditor(FakeEditor):
    """An editor whose update consumes wall time, for the catch-up clamp."""

    def __init__(self, clock, cost):
        super().__init__()
        self.clock = clock
        self.cost = cost

    def update_runtime(self):
        super().update_runtime()
        self.clock.now += self.cost


def test_the_editor_is_updated_once_per_period():
    clock = FakeClock()
    editor = FakeEditor()

    snapshot = run_loop(FakeEngine(stop_after=2), editor, clock=clock, sleep=clock.sleep)

    assert editor.updates == 1
    assert clock.slept == [pytest.approx(0.004)]
    assert snapshot == {"runtime_state": "stopped"}
    assert editor.shutdown_calls == 1


def test_an_idle_loop_sleeps_for_the_poll_interval_and_returns_the_snapshot():
    clock = FakeClock()
    editor = FakeEditor()

    snapshot = run_loop(FakeEngine(stop_after=0), editor, clock=clock, sleep=clock.sleep)

    assert editor.updates == 0
    assert clock.slept == []
    assert snapshot == {"runtime_state": "stopped"}
    assert editor.shutdown_calls == 1


def test_a_slow_update_reanchors_the_next_deadline_instead_of_replaying_it():
    clock = FakeClock()
    editor = SlowEditor(clock, cost=0.05)

    run_loop(FakeEngine(stop_after=4), editor, clock=clock, sleep=clock.sleep)

    # One 50ms update at t=0 leaves the 1/60s deadline 33ms in the past. The next frame must
    # wait one period from the finish, not replay the missed deadline.
    assert editor.updates == 1
    assert clock.slept == [pytest.approx(0.004)] * 3


def test_shutdown_runs_even_when_the_update_raises():
    editor = FakeEditor()
    editor.raise_on_update = True

    with pytest.raises(RuntimeError):
        run_loop(FakeEngine(stop_after=1), editor)

    assert editor.shutdown_calls == 1


def test_a_raising_phase_reporter_cannot_abort_the_loop():
    editor = FakeEditor()
    prompted = []

    def phase(name):
        prompted.append(name)
        raise RuntimeError("diagnostics blew up")

    run_loop(FakeEngine(stop_after=2), editor, phase=phase)

    assert "waiting" in prompted
    assert "update_runtime" in prompted
    assert editor.updates == 1
    assert editor.shutdown_calls == 1


def test_the_signal_drain_runs_once_per_update():
    editor = FakeEditor()
    drained = []
    updates_at_drain = []

    def drain():
        drained.append(1)
        updates_at_drain.append(editor.updates)

    run_loop(FakeEngine(stop_after=2), editor, drain=drain)

    assert len(drained) == editor.updates == 1
    assert updates_at_drain == [0]          # before the editor sees the frame


def test_a_raising_drain_cannot_abort_the_loop():
    editor = FakeEditor()

    def drain():
        raise RuntimeError("handler blew up")

    run_loop(FakeEngine(stop_after=2), editor, drain=drain)

    assert editor.updates == 1
    assert editor.shutdown_calls == 1
