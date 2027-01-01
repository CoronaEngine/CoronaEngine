"""Host controls remain independent of reflection registration."""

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


def test_should_stop_reports_the_host_flag():
    native.install(SimpleNamespace(should_stop=lambda: True))
    assert native.should_stop() is True


def test_should_stop_refuses_once_when_the_binding_is_missing(caplog):
    native.install(object())

    for _ in range(2):
        with pytest.raises(BridgeError) as error:
            native.should_stop()
        assert error.value.code == "NATIVE_UNAVAILABLE"

    assert caplog.text.count("event=host.binding.unavailable") == 1
