"""Host controls remain independent of reflection registration."""

import logging
from types import SimpleNamespace

import pytest

from shared.errors import BridgeError
from host import native


@pytest.fixture(autouse=True)
def clean_native():
    native.reset()
    yield
    native.reset()


def test_no_string_dispatch():
    assert not hasattr(native, "call")
    assert not hasattr(native, "functions")


def test_missing_module_is_native_unavailable():
    native.install(None)
    with pytest.raises(BridgeError) as error:
        native.require()
    assert error.value.code == "NATIVE_UNAVAILABLE"


def test_logging_uses_reflection_and_only_downgrades_optional_tool_errors():
    from host.logging import CppLoggingHandler

    messages = []
    native.install(SimpleNamespace(log=SimpleNamespace(write=lambda *args: messages.append(args))))
    handler = CppLoggingHandler()
    for text in ("Failed to load tools from config: missing api_key", "missing asset"):
        handler.emit(logging.LogRecord("test", logging.ERROR, __file__, 1, text, (), None))
    assert messages == [("WARNING", "Failed to load tools from config: missing api_key"),
                        ("ERROR", "missing asset")]


def test_should_stop_reports_the_host_flag():
    native.install(SimpleNamespace(_context=SimpleNamespace(should_stop=lambda: True)))
    assert native.should_stop() is True


def test_should_stop_refuses_once_when_the_binding_is_missing(caplog):
    native.install(object())

    for _ in range(2):
        with pytest.raises(BridgeError) as error:
            native.should_stop()
        assert error.value.code == "NATIVE_UNAVAILABLE"

    assert caplog.text.count("event=host.binding.unavailable") == 1
