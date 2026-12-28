"""Single-project document history. File snapshots never come from RPC or journal data."""
from __future__ import annotations

from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import dataclass, field
from functools import wraps
from pathlib import Path

import editor_leases
import project_service
import signals
from archive.portable import atomic_replace
from errors import BridgeError

LIMIT = 64 * 1024 * 1024


@dataclass
class Group:
    id: str
    owner: tuple
    agent: str | None
    before: dict[Path, bytes | None] = field(default_factory=dict)
    after: dict[Path, bytes | None] = field(default_factory=dict)
    events: list = field(default_factory=list)

    @property
    def size(self):
        return sum(len(data) for files in (self.before, self.after)
                   for data in files.values() if data)


_active = ContextVar("document_group", default=None)
_session = None
_done: list[Group] = []
_undone: list[Group] = []


def _owner():
    origin = signals.current_origin()
    if origin and origin.user_id:
        return ("user", origin.user_id)
    return ("connection", origin.client_id if origin else "runtime")


def _select(context):
    global _session
    if _session != context.token:
        _done.clear()
        _undone.clear()
        _session = context.token


def _read(path):
    try:
        return path.read_bytes()
    except FileNotFoundError:
        return None


def _check_path(path, root):
    if path.resolve() != root.resolve() / path.relative_to(root):
        raise BridgeError("CONFLICT", "文档路径已改变，已停止写入")


def _restore(files):
    for path, data in files.items():
        if _read(path) == data:
            continue
        if data is None:
            path.unlink(missing_ok=True)
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            atomic_replace(path, data)


def write(files, replace=atomic_replace):
    """Capture both generated output and source, including absence before creation."""
    group = _active.get()
    context = project_service.operation_session()
    editor_leases.check_files(context, files)
    root = context.root
    for path in files:
        _check_path(path, root)
        if path not in group.before:
            group.before[path] = _read(path)
    for path, data in files.items():
        if data is None:
            path.unlink(missing_ok=True)
        else:
            replace(path, data)
        group.after[path] = data


def committed(callback):
    group = _active.get()
    if group is None:
        callback()
    else:
        group.events.append(callback)


def _log(context, action, **details):
    import editor_operations
    editor_operations.record(context, "project", action, {}, **details)


@contextmanager
def transaction():
    if _active.get() is not None:
        yield _active.get()
        return
    with project_service.project_access():
        context = project_service.operation_session()
        if context is None:
            raise BridgeError("NO_ACTIVE_PROJECT", "No project is open")
        _select(context)
        origin = signals.current_origin() or signals.OperationOrigin("runtime")
        with signals.operation_scope(origin):
            group = Group(signals.current_origin().transaction_id, _owner(),
                          origin.agent_id or origin.client_id if origin.source == "external-agent" else None)
            token = _active.set(group)
            try:
                yield group
            except Exception as error:
                if group.before:
                    try:
                        _restore(group.before)
                    except OSError as exc:
                        _log(context, "transaction.rollback", status="failed")
                        raise BridgeError("SAVE_FAILED", f"恢复原文件失败：{exc}") from error
                    _log(context, "transaction.rollback", status="conflict" if
                         getattr(error, "code", None) == "CONFLICT" else "failed")
                raise
            finally:
                _active.reset(token)
            if group.before != group.after:
                _undone[:] = [g for g in _undone if g.owner != group.owner]
                _done.append(group)
                while len(_done) + len(_undone) > 1 and (
                        len(_done) + len(_undone) > 100 or
                        sum(g.size for g in _done + _undone) > LIMIT):
                    (_undone if _undone else _done).pop(0)
            for emit in group.events:
                emit()
            group.events.clear()


def document_edit(fn):
    @wraps(fn)
    def run(*args, **kwargs):
        with transaction():
            return fn(*args, **kwargs)
    return run


def _context(payload):
    context = project_service.operation_session()
    if not context or payload.get("session") != context.token:
        raise BridgeError("CONFLICT", "当前存档已切换")
    _select(context)
    return context


def apply_history(payload, redo=False):
    with project_service.project_access():
        context = _context(payload)
        owner = _owner()
        if owner == ("connection", "mcp-unidentified"):
            raise BridgeError("CONFLICT", "缺少可识别的 Agent 连接")
        source, destination = (_undone, _done) if redo else (_done, _undone)
        origin = signals.current_origin()
        agent = (origin.agent_id or origin.client_id) if origin and origin.source == "external-agent" else None
        group = next((g for g in reversed(source)
                      if g.owner == owner and (agent is None or g.agent == agent)), None)
        if not group:
            raise BridgeError("INVALID_ARGUMENT", "没有可重做的文档事务" if redo else "没有可撤销的文档事务")
        if payload.get("transactionId", group.id) != group.id:
            raise BridgeError("CONFLICT", "最近的文档事务已改变")
        expected, target = (group.before, group.after) if redo else (group.after, group.before)
        action = "transaction.redo" if redo else "transaction.undo"
        files = [p.relative_to(context.root).as_posix() for p in expected]
        editor_leases.check_files(context, expected)
        for path, data in expected.items():
            _check_path(path, context.root)
            if _read(path) != data:
                _log(context, action, status="conflict", relatedTransactionId=group.id, files=files)
                raise BridgeError("CONFLICT", f"{path.name} 已被修改，已保留当前版本")
        try:
            _restore(target)
        except OSError as error:
            _log(context, action, status="failed", relatedTransactionId=group.id, files=files)
            _restore(expected)
            raise BridgeError("SAVE_FAILED", str(error)) from error
        source.remove(group)
        destination.append(group)
        _log(context, action, relatedTransactionId=group.id, files=files)
        return {"transactionId": group.id, "files": files}


def commit(payload):
    """Only version-checked document edits can be submitted as one undo step."""
    edits = payload.get("edits")
    if not isinstance(edits, list) or not edits:
        raise BridgeError("INVALID_ARGUMENT", "Expected document edits")
    with transaction() as group:
        context = _context(payload)
        results = []
        for edit in edits:
            if not isinstance(edit, dict) or not isinstance(edit.get("revision"), str):
                raise BridgeError("INVALID_ARGUMENT", "Document revision required")
            method = edit.get("method")
            if method not in ("ui.save", "blueprint.save", "blueprint.delete"):
                raise BridgeError("INVALID_ARGUMENT", "Unsupported document edit")
            params = {**edit, "scene": context.scene_handle, "session": context.token,
                      "overwrite_page": False}
            result = signals.dispatch(method, params)
            if method == "ui.save" and not result["saved"]:
                raise BridgeError("CONFLICT", "UI 文档已更改，已停止整组写入")
            results.append(result)
        return {"transactionId": group.id, "results": results}


signals.register("editor.commit", commit)
signals.register("editor.undo", apply_history)
signals.register("editor.redo", lambda payload: apply_history(payload, True))
