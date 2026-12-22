"""The drain must always settle what it takes.

A taken request that never gets settled leaves the page waiting forever, and an exception raised
between `signal_take` and `signal_settle` used to do exactly that (an `UnboundLocalError` in the
drain's own logging). These tests hold that contract: every take ends in a settle.
"""

import sys
import types

import pytest

from host import bootstrap


class FakeNative:
    def __init__(self, request):
        self.request = request
        self.settled = []

    def signal_take(self):
        request, self.request = self.request, None
        return request

    def signal_settle(self, request_id, ok, payload):
        self.settled.append((request_id, ok, payload))


@pytest.fixture
def fake_modules(monkeypatch):
    """Stand in for the modules the drain imports, without touching the archive or the bridge."""

    def install(dispatch):
        signals = types.ModuleType("signals")
        signals.dispatch = dispatch
        signals.failure_payload = lambda error: {
            "code": getattr(error, "code", "SERVICE_FAILED"),
            "message": str(error),
        }
        project_service = types.ModuleType("project_service")
        blueprint_service = types.ModuleType("blueprint_service")
        monkeypatch.setitem(sys.modules, "signals", signals)
        monkeypatch.setitem(sys.modules, "project_service", project_service)
        monkeypatch.setitem(sys.modules, "blueprint_service", blueprint_service)
        monkeypatch.setitem(sys.modules, "ui_service", types.ModuleType("ui_service"))

    return install


def test_success_settles_the_request(monkeypatch, fake_modules):
    fake_modules(lambda name, payload: {"ok": True, "name": name})
    native = FakeNative((7, "project.import", {"path": "scene.xml"}))
    monkeypatch.setattr(bootstrap, "native", native)

    bootstrap._drain_signals()

    assert native.settled == [(7, True, {"ok": True, "name": "project.import"})]


def test_failure_still_settles_the_request(monkeypatch, fake_modules):
    class Refusal(Exception):
        code = "ACTOR_CREATE_FAILED"

    def refuse(name, payload):
        raise Refusal("actor.create failed")

    fake_modules(refuse)
    native = FakeNative((9, "project.import", {}))
    monkeypatch.setattr(bootstrap, "native", native)

    bootstrap._drain_signals()

    assert len(native.settled) == 1
    request_id, ok, payload = native.settled[0]
    assert (request_id, ok) == (9, False)
    assert payload["code"] == "ACTOR_CREATE_FAILED"
    assert "actor.create failed" in payload["message"]


def test_no_request_means_no_settle(monkeypatch, fake_modules):
    fake_modules(lambda name, payload: {})
    native = FakeNative(None)
    monkeypatch.setattr(bootstrap, "native", native)

    bootstrap._drain_signals()

    assert native.settled == []
