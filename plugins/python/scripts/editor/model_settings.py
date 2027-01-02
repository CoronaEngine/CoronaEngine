"""User-level model settings. Never serialize credentials to the UI or project."""
import base64
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import sys
from urllib.parse import urlsplit
from uuid import uuid4

from shared.errors import BridgeError

DEFAULT_ENDPOINT = "http://127.0.0.1:11434/v1/chat/completions"
_session_key = None


def _path():
    root = Path(os.getenv("LOCALAPPDATA") or Path.home() / ".config")
    return root / "CoronaEngine" / "model.json"


def endpoint(value):
    if not isinstance(value, str) or not value.strip() or len(value) > 2048:
        raise BridgeError("INVALID_ARGUMENT", "请填写模型服务地址")
    value = value.strip().rstrip("/")
    try:
        url = urlsplit(value)
        host = url.hostname
        port = url.port
    except ValueError:
        raise BridgeError("INVALID_ARGUMENT", "服务地址或端口无效") from None
    if (not host or port == 0 or url.username is not None or any(c in value for c in "?#\\")
            or any(c.isspace() or ord(c) < 32 for c in value)):
        raise BridgeError("INVALID_ARGUMENT", "地址中不能包含账号、密码、空格或查询参数")
    if url.scheme != "https" and not (url.scheme == "http" and host in ("localhost", "127.0.0.1", "::1")):
        raise BridgeError("INVALID_ARGUMENT", "远程服务请使用 HTTPS，本机服务可用 HTTP")
    if not url.path:
        value += "/v1"
    if not value.endswith("/chat/completions"):
        value += "/chat/completions"
    return value


def _dpapi(data, address, decrypt=False):
    """Bind the protected key to both the current Windows user and the exact endpoint."""
    import ctypes as c

    class Blob(c.Structure):
        _fields_ = [("size", c.c_uint32), ("data", c.c_void_p)]

    def blob(raw):
        return Blob(len(raw), c.cast(c.create_string_buffer(raw), c.c_void_p))

    src, entropy, out = blob(data), blob(address.encode()), Blob()
    api = c.windll.crypt32
    fn = api.CryptUnprotectData if decrypt else api.CryptProtectData
    if not fn(c.byref(src), None, c.byref(entropy), None, None, 1, c.byref(out)):
        raise OSError("DPAPI")
    try:
        return c.string_at(out.data, out.size)
    finally:
        c.windll.kernel32.LocalFree(c.c_void_p(out.data))


@dataclass(frozen=True)
class Connection:
    endpoint: str
    model: str
    key: str = field(default="", repr=False)
    source: str = "none"

    def public(self):
        return dict(endpoint=self.endpoint, model=self.model, host=urlsplit(self.endpoint).hostname,
                    keySource=self.source, persistentKey=sys.platform == "win32", saved=_path().exists())


def _environment():
    address = endpoint(os.getenv("CORONA_MODEL_ENDPOINT") or DEFAULT_ENDPOINT)
    key = os.getenv("CORONA_MODEL_API_KEY", "")
    return Connection(address, os.getenv("CORONA_MODEL_NAME", ""), key, "env" if key else "none")


def current():
    try:
        path = _path()
        if not path.exists():
            return _environment()
        data = json.loads(path.read_text(encoding="utf-8"))
        address = endpoint(data["endpoint"])
        model = data["model"]
        if not isinstance(model, str):
            raise ValueError()
        if data.get("protected"):
            key = _dpapi(base64.b64decode(data["protected"]), address, True).decode()
            return Connection(address, model, key, "saved")
        if data.get("env"):
            env = _environment()
            if address == env.endpoint and env.key:
                return Connection(address, model, env.key, "env")
        if _session_key and _session_key[0] == address:
            return Connection(address, model, _session_key[1], "session")
        return Connection(address, model)
    except (OSError, ValueError, KeyError, TypeError, ImportError, AttributeError):
        raise BridgeError("SERVICE_FAILED", "无法读取模型配置，请重新配置服务和密钥") from None


def public():
    try:
        return current().public()
    except BridgeError as exc:
        return dict(Connection("", "").public(), error=exc.message)


def draft(payload):
    address = endpoint(payload.get("endpoint"))
    model = payload.get("model")
    if not isinstance(model, str) or not 0 < len(model.strip()) <= 256:
        raise BridgeError("INVALID_ARGUMENT", "请输入模型名称")
    key = payload.get("apiKey", "")
    if not isinstance(key, str) or len(key) > 4096 or (key and not key.isprintable()):
        raise BridgeError("INVALID_ARGUMENT", "密钥格式无效")
    key, model = key.strip(), model.strip()
    if key:
        if not key.isascii() or " " in key:
            raise BridgeError("INVALID_ARGUMENT", "请检查密钥是否包含空格或非英文字符")
        return Connection(address, model, key, "saved" if sys.platform == "win32" else "session")
    if payload.get("keepKey") is True:
        old = current()
        if address != old.endpoint:
            raise BridgeError("INVALID_ARGUMENT", "服务地址已更改，请重新输入密钥或选择不使用密钥")
        return Connection(address, model, old.key, old.source)
    return Connection(address, model)


def save(config):
    global _session_key
    path = _path()
    tmp = path.with_name(uuid4().hex + ".tmp")
    try:
        data = dict(endpoint=config.endpoint, model=config.model, env=config.source == "env")
        if config.source == "saved":
            data["protected"] = base64.b64encode(_dpapi(config.key.encode(), config.endpoint)).decode()
        path.parent.mkdir(parents=True, exist_ok=True)
        try:
            with tmp.open("x", encoding="utf-8") as out:
                json.dump(data, out, ensure_ascii=False)
            os.replace(tmp, path)
        finally:
            tmp.unlink(missing_ok=True)
        _session_key = (config.endpoint, config.key) if config.source == "session" else None
    except (OSError, ImportError, AttributeError):
        raise BridgeError("SERVICE_FAILED", "无法安全保存模型配置，请检查系统加密服务及目录权限") from None


def reset():
    global _session_key
    _path().unlink(missing_ok=True)
    _session_key = None
