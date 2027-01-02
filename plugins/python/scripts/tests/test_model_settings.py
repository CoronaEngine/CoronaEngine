import json
import sys
import time

import pytest

from editor import agent, chat, model_settings as settings
from shared import project_service
from shared.errors import BridgeError


@pytest.fixture
def configure(monkeypatch, tmp_path):
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path))
    monkeypatch.setenv("CORONA_MODEL_ENDPOINT", "https://example.org/v1/chat/completions")
    monkeypatch.setenv("CORONA_MODEL_API_KEY", "env-private")
    monkeypatch.setenv("CORONA_MODEL_NAME", "env-model")
    monkeypatch.setattr(settings, "_session_key", None)
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path / "project", "scene": 1})
    token = project_service.operation_session().token

    def rpc(operation, **params):
        return chat.chat(dict(session=token, action="modelSettings", agent=agent.NAME,
                              operation=operation, **params))

    return rpc


def test_save_keep_clear_and_reset(configure, tmp_path):
    args = dict(model="test", endpoint="http://localhost:11434/v1")
    public = configure("save", **args, apiKey="test-private")
    assert public["endpoint"] == "http://localhost:11434/v1/chat/completions"
    assert "private" not in str(public)
    data = settings._path().read_text(encoding="utf-8")
    assert "private" not in data
    assert not (tmp_path / "project").exists()
    assert settings.current().key == "test-private"
    if sys.platform == "win32":
        assert json.loads(data)["protected"]
        assert settings._session_key is None
    configure("save", **args, keepKey=True)
    assert settings.current().key == "test-private"
    with pytest.raises(BridgeError):
        configure("save", endpoint="https://other.example/v1", model="x", keepKey=True)
    configure("save", **args, keepKey=False)
    assert not settings.current().key
    assert configure("reset")["model"] == "env-model"
    assert settings.current().key == "env-private"


def test_test_connection_does_not_save_or_share_key(configure, monkeypatch):
    calls = []

    def complete(config, messages, timeout):
        calls.append((config, messages))
        return "OK"

    monkeypatch.setattr(agent, "complete", complete)
    probe = configure("test", endpoint="https://other.example", model="draft")
    for _ in range(100):
        status = configure("status", **probe)
        if not status.get("pending"):
            break
        time.sleep(.01)
    assert status["ok"]
    connection, messages = calls[0]
    assert connection.model == "draft" and not connection.key
    assert connection.endpoint == "https://other.example/v1/chat/completions"
    assert messages == [{"role": "user", "content": "Reply with OK."}]
    assert not settings._path().exists() and settings.current().model == "env-model"


@pytest.mark.parametrize("url", ["http://remote.test/v1", "https://name:secret@example.org",
                                 "https://example.org?key=secret", "file:///local", "https://[", ""])
def test_invalid_address(configure, url):
    with pytest.raises(BridgeError):
        configure("save", endpoint=url, model="draft")
