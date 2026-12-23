"""The bridge wrapper translates native behaviour into the codes callers branch on."""

import pytest

from bridge import available, call
from errors import BridgeError
from host import native


class FakeModule:
    def __init__(self, results=None, functions=(), error=None, stop=None):
        self.results = dict(results or {})
        self.calls = []
        self.functions = list(functions)
        self.error = error
        self.stop = stop
        self.__reflection__ = {"functions": self}

    def __getitem__(self, name):
        return lambda *args: self.invoke(name, *args)

    def invoke(self, name, *args):
        self.calls.append((name, args))
        if self.error is not None:
            raise self.error
        return self.results.get(name)

    def __iter__(self):
        return iter(self.functions)

    def should_stop(self):
        return bool(self.stop)


@pytest.fixture(autouse=True)
def clean_native():
    native.reset()
    yield
    native.reset()


def test_calls_use_the_current_generated_binding_without_dynamic_dispatch():
    class Module:
        __reflection__ = {"functions": {"scene.create": lambda name: "created " + name}}

        def dynamic_call(self, *args):
            raise AssertionError("unexpected dynamic lookup")

    module = Module()
    native.install(module)
    assert call("scene.create", "main") == "created main"
    assert available() == ["scene.create"]
    module.__reflection__ = {"functions": {"scene.create": lambda name: "new " + name}}
    assert call("scene.create", "main") == "new main"
    with pytest.raises(BridgeError, match="unknown function"):
        call("actor.missing")


def test_a_call_forwards_the_registered_name_and_arguments():
    module = FakeModule(results={"scene.create": 7})
    native.install(module)

    assert call("scene.create", "main") == 7
    assert module.calls == [("scene.create", ("main",))]


def test_a_description_is_passed_through_unchanged():
    module = FakeModule(results={"actor.create": 3})
    native.install(module)

    assert call("actor.create", 1, {"name": "box"}) == 3
    assert module.calls == [("actor.create", (1, {"name": "box"}))]


def test_a_missing_module_is_native_unavailable():
    with pytest.raises(BridgeError) as error:
        call("scene.create")
    assert error.value.code == "NATIVE_UNAVAILABLE"


def test_a_module_without_reflection_is_native_unavailable():
    native.install(object())

    with pytest.raises(BridgeError) as error:
        call("scene.create")
    assert error.value.code == "NATIVE_UNAVAILABLE"


def test_a_native_error_becomes_service_failed():
    native.install(FakeModule(error=ValueError("unknown function: scene.create")))

    with pytest.raises(BridgeError) as error:
        call("scene.create")
    assert error.value.code == "SERVICE_FAILED"
    assert "unknown function" in error.value.message


def test_available_queries_the_registry_every_time():
    module = FakeModule(functions=["scene.create"])
    native.install(module)

    assert available() == ["scene.create"]
    module.functions = ["scene.create", "actor.create"]
    assert available() == ["scene.create", "actor.create"]


def test_should_stop_reports_the_host_flag():
    native.install(FakeModule(stop=True))
    assert native.should_stop() is True


def test_should_stop_refuses_once_when_the_binding_is_missing(caplog):
    native.install(object())

    for _ in range(2):
        with pytest.raises(BridgeError) as error:
            native.should_stop()
        assert error.value.code == "NATIVE_UNAVAILABLE"

    assert caplog.text.count("event=host.binding.unavailable") == 1
