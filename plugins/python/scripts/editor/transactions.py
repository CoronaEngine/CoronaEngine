"""Single-project document history. File snapshots never come from RPC or journal data."""
from __future__ import annotations

from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import dataclass, field, replace
from functools import wraps
import logging
from pathlib import Path
from uuid import uuid4

from editor import leases as editor_leases
from editor import scene as editor_scene
from shared import project_service
from shared import signals
from archive.portable import atomic_replace
from shared.errors import BridgeError

LIMIT = 64 * 1024 * 1024


@dataclass
class Group:
    id: str
    owner: tuple
    ticket: str | None
    scene_changes: list[editor_scene.Change] = field(default_factory=list)
    task_id: str | None = None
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


def _compensate(context, before, attempted, error):
    """Only reverse our own output. Keep any newer external file and report its path."""
    failed = []
    for path, value in reversed(list(attempted.items())):
        try:
            _check_path(path, context.root)
            current = _read(path)
            if current == before[path]:
                continue
            if current != value:
                raise BridgeError("CONFLICT", "文件已被其他程序修改")
            _restore({path: before[path]})
        except (OSError, BridgeError):
            failed.append(path.relative_to(context.root).as_posix())
    if failed:
        details = {**(getattr(error, "details", None) or {}), "unrestoredFiles": failed}
        _log(context, "transaction.rollback", status="failed", **details)
        raise BridgeError("SAVE_FAILED", "部分文件无法安全恢复，请核对存档", details) from error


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
        group.after[path] = data
        if data is None:
            path.unlink(missing_ok=True)
        else:
            replace(path, data)


def committed(callback):
    group = _active.get()
    if group is None:
        callback()
    else:
        group.events.append(callback)


def _log(context, action, **details):
    from editor import operations as editor_operations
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
            group = Group(signals.current_origin().transaction_id, origin.participant,
                          origin.history_ticket(), task_id=origin.task_id)
            token = _active.set(group)
            try:
                yield group
            except Exception as error:
                if group.before or group.scene_changes:
                    _compensate(context, group.before, group.after, error)
                    _log(context, "transaction.rollback", status="conflict" if
                         getattr(error, "code", None) == "CONFLICT" else "failed")
                raise
            finally:
                _active.reset(token)
            if group.scene_changes or group.before != group.after:
                _undone[:] = [g for g in _undone if g.owner != group.owner]
                _done.append(group)
                while len(_done) + len(_undone) > 1 and (
                        len(_done) + len(_undone) > 100 or
                        sum(g.size for g in _done + _undone) > LIMIT):
                    (_undone if _undone else _done).pop(0)
            for emit in group.events:
                try:
                    emit()
                except Exception:
                    # The write is committed. Retrying it could overwrite a later edit.
                    logging.getLogger(__name__).exception("Failed to publish transaction %s", group.id)
            group.events.clear()
            if group.scene_changes:
                _log(context, "transaction.commit", status="queued",
                     sceneCount=len(group.scene_changes), files=[
                         p.relative_to(context.root).as_posix() for p in group.after])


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


def apply_history(payload, redo=False, *, ticket=None, scene_keys=None):
    with project_service.project_access():
        context = _context(payload)
        origin = signals.current_origin() or signals.OperationOrigin("runtime")
        if origin.client_id == "mcp-unidentified":
            raise BridgeError("CONFLICT", "缺少可识别的 Agent 连接")
        source, destination = (_undone, _done) if redo else (_done, _undone)
        group = next((g for g in reversed(source)
                      if origin.can_replay(g.owner, g.ticket, ticket)), None)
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
        with signals.operation_scope(replace(origin, transaction_id=uuid4().hex, task_id=group.task_id)):
            attempted = {}
            try:
                if group.scene_changes:
                    changes = group.scene_changes if redo else editor_scene._reverse(group.scene_changes)
                    editor_scene.preflight(context, changes, scene_keys)
                    _log(context, "transaction.begin", status="lifecycle", relatedTransactionId=group.id)
                for path, data in target.items():
                    attempted[path] = data
                    _restore({path: data})
                if group.scene_changes:
                    editor_scene._apply(context, changes, scene_keys,
                                        "property.redo" if redo else "property.undo", group.id)
            except Exception as error:
                _compensate(context, expected, attempted, error)
                _log(context, action, status="conflict" if getattr(error, "code", None) == "CONFLICT"
                     else "failed", relatedTransactionId=group.id, files=files)
                if isinstance(error, OSError):
                    raise BridgeError("SAVE_FAILED", str(error)) from error
                raise
            source.remove(group)
            destination.append(group)
            _log(context, action, relatedTransactionId=group.id, files=files)
            return {"transactionId": group.id, "files": files, "sceneCount": len(group.scene_changes)}


def commit(payload, *, scene_keys=None):
    """One history entry for versioned documents and optional single-scene actor fields."""
    edits = payload.get("edits")
    if not isinstance(edits, list) or not edits:
        raise BridgeError("INVALID_ARGUMENT", "Expected document edits")
    origin = signals.current_origin() or signals.OperationOrigin("runtime")
    task = payload.get("taskId")
    if task is not None and (not isinstance(task, str) or not task.strip() or len(task) > 128):
        raise BridgeError("INVALID_ARGUMENT", "无效任务编号")
    with signals.operation_scope(replace(origin, transaction_id=uuid4().hex,
                                         task_id=origin.task_id or task)), transaction() as group:
        context = _context(payload)
        if "commands" in payload:
            editor_scene._context(payload)
            group.scene_changes = editor_scene._validate(payload["commands"])
            editor_scene.preflight(context, group.scene_changes, scene_keys)
            _log(context, "transaction.begin", status="lifecycle", sceneCount=len(group.scene_changes))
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
        # The SDK queues changes. Submit last, after all fallible document writes.
        if group.scene_changes:
            editor_scene._apply(context, group.scene_changes, scene_keys, "agent.property")
        return {"transactionId": group.id, "results": results, "sceneCount": len(group.scene_changes),
                **({"historyKey": group.ticket} if group.ticket else {})}


signals.register("editor.commit", commit)
signals.register("editor.undo", apply_history)
signals.register("editor.redo", lambda payload: apply_history(payload, True))
