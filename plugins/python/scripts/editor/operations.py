"""Shared editor journal. Only the runtime chooses the destination and origin."""
from collections import deque
from hashlib import sha256
import json
import logging
from threading import RLock
import time
from uuid import uuid4

from editor import leases as editor_leases
from shared import project_service
from shared import signals
from shared.errors import BridgeError

_lock = RLock()
_recent = deque(maxlen=1000)
_session = None
_interrupted = []
_persist_error = False
_log = logging.getLogger(__name__)


def _path(root):
    path = root / "logs" / "operations.jsonl"
    if path.resolve() != root.resolve() / "logs" / "operations.jsonl":
        raise OSError("Journal must stay inside the project")
    return path


def _select(session, root):
    global _session, _persist_error
    if _session == session:
        return
    _recent.clear()
    _interrupted.clear()
    _persist_error = False
    _session = session
    # Bound reopen work independently of the age of the project. A truncated
    # first line or a partially written final record is not a valid operation.
    try:
        with _path(root).open("rb") as stream:
            size = stream.seek(0, 2)
            stream.seek(max(0, size - 2 * 1024 * 1024))
            lines = stream.read().splitlines()
        pending = {}
        for line in lines[-_recent.maxlen:]:
            try:
                entry = json.loads(line)
            except (ValueError, RecursionError):
                continue
            if isinstance(entry, dict) and "id" in entry and "domain" in entry:
                _recent.append(entry)
                # Archive data is evidence only, never a source of writes or credentials.
                tx = entry.get("transactionId")
                if entry.get("domain") != "project" or not isinstance(tx, str):
                    continue
                action = entry.get("action")
                if action == "transaction.begin":
                    pending[tx] = entry.get("taskId")
                elif action in ("transaction.commit", "transaction.rollback", "transaction.undo", "transaction.redo"):
                    pending.pop(tx, None)
        _interrupted.extend({"transactionId": tx, "taskId": task} for tx, task in pending.items())
    except FileNotFoundError:
        pass
    except (OSError, RuntimeError):
        _persist_error = True
        _log.exception("Cannot restore recent editor operations")


def journal_status(context):
    with _lock:
        _select(context.token, context.root)
        return {"interrupted": list(_interrupted), "persistenceError": _persist_error}


def record(context, domain, action, target, *, source="user", status="success", **details):
    global _persist_error
    if context is None:
        return
    session, root = context.token, context.root
    origin = signals.current_origin()
    if origin and origin.source != "user":
        source = origin.source
    agent = origin.agent_id if origin else None
    if source == "external-agent" and not agent and origin:
        from editor.chat import paired_name
        agent = paired_name(session, origin.client_id)
    if source == "user" and (action.startswith("agent.") or
                             (origin and origin.task_id and origin.task_id.startswith(("assistant-", "edu-")))):
        source = "builtin-ai"
        task = origin.task_id if origin and origin.task_id else target.get("objectId")
        if isinstance(task, str) and task.startswith("assistant-model-"):
            from editor.agent import NAME
            agent = NAME
        else:
            agent = "教学助手"
    with _lock:
        _select(session, root)
        entry = dict(id=uuid4().hex, timestamp=time.time_ns() // 1_000_000,
                     domain=domain, action=action, target=target, source=source,
                     status=status, sceneId=context.scene_id,
                     sessionId=sha256(session.encode()).hexdigest()[:32],
                     clientId=origin.client_id if origin else None,
                     userId=origin.user_id if origin else None,
                     agentId=agent,
                     taskId=origin.task_id if origin else None,
                     transactionId=origin.transaction_id if origin else uuid4().hex,
                     **details)
        if origin and origin.edit_id:
            entry["editId"] = origin.edit_id
        if origin and origin.document_leases:
            entry["editIds"] = editor_leases.document_ids(origin.document_leases)
        _recent.append(entry)
        try:
            path = _path(root)
            path.parent.mkdir(exist_ok=True)
            line = json.dumps(entry, ensure_ascii=False, allow_nan=False)
            # A crash may have left an incomplete JSON line. Never glue a new record to it.
            with path.open("a+b") as stream:
                if stream.tell():
                    stream.seek(-1, 2)
                    if stream.read(1) != b"\n":
                        stream.write(b"\n")
                stream.write((line + "\n").encode("utf-8"))
        except (OSError, ValueError, TypeError, RuntimeError):
            _persist_error = True
            # A failed journal write must never cause a successful edit to be retried.
            _log.exception("Cannot persist editor operation")


def _context(payload):
    context = project_service.operation_session()
    if context is None or payload.get("session") != context.token:
        raise BridgeError("CONFLICT", "Editor session has changed")
    return context


def changes(before, after, path=()):
    """Use stable object IDs for widgets, nodes and links, including layer order."""
    if before == after and type(before) is type(after):
        return
    if isinstance(before, dict) and isinstance(after, dict):
        for key in sorted(before.keys() | after.keys()):
            if key not in before or key not in after:
                yield {"path": [*path, key], "before": before.get(key), "after": after.get(key)}
            else:
                yield from changes(before[key], after[key], (*path, key))
        return
    if isinstance(before, list) and isinstance(after, list) and all(
            isinstance(item, dict) and isinstance(item.get("id"), str) for item in before + after):
        left, right = ({item["id"]: item for item in items} for items in (before, after))
        if list(left) != list(right):
            yield {"path": [*path, "$order"], "before": list(left), "after": list(right)}
        yield from changes(left, right, path)
        return
    yield {"path": list(path), "before": before, "after": after}


def _append(payload):
    context = _context(payload)
    edits = payload.get("edits", [payload])
    if (not isinstance(edits, list) or not edits
            or payload.get("scene", context.scene_handle) != context.scene_handle):
        raise BridgeError("INVALID_ARGUMENT", "Invalid editor operation group")
    for edit in edits:
        if (not isinstance(edit, dict)
                or edit.get("domain") not in ("ui", "scene", "asset", "blueprint", "project")
                or not isinstance(edit.get("action"), str) or edit["action"].startswith("edit.")
                or not isinstance(edit.get("target"), dict)):
            raise BridgeError("INVALID_ARGUMENT", "Invalid editor operation")
    # Client correlation labels never replace the server-assigned identity.
    labels = {k: payload[k] for k in ("operationId", "relatedTransactionId")
              if isinstance(payload.get(k), str) and len(payload[k]) <= 128}
    with project_service.project_access(), editor_leases.record_scope(_context(payload), payload, edits):
        for edit in edits:
            record(context, edit["domain"], edit["action"], edit["target"],
                   status="error" if edit["action"] == "editor.error" else "success",
                   before=edit.get("before"), after=edit.get("after"), **labels)
    return True


def _read(payload):
    context = _context(payload)
    session, root = context.token, context.root
    with _lock:
        _select(session, root)
        filters = {key: payload[key] for key in
                   ("userId", "clientId", "agentId", "taskId", "transactionId", "domain")
                   if key in payload}
        return [row for row in _recent
                if all(row.get(key) == value for key, value in filters.items())]


def _session_info(payload):
    context = project_service.operation_session()
    if not context or payload.get("scene") != context.scene_handle:
        return None
    if payload.get("capabilities"):
        from host import mcp
        state = mcp.status()
        return {"token": context.token, "mcp": state["phase"] not in ("off", "error"),
                "mcpState": state, "mixedCommit": True,
                "journal": journal_status(context)}
    return context.token


def _mcp(payload):
    from host import mcp
    return mcp.control(payload)


signals.register("editor.mcp", _mcp)
signals.register("editor.session", _session_info)
signals.register("editor.record", _append)
signals.register("editor.recent", _read)
