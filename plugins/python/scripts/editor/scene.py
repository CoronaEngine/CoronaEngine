"""Single-scene field transactions. SDK setters queue writes; rollback is compensating."""
from dataclasses import dataclass, replace
from math import isfinite
from struct import pack, unpack
from uuid import uuid4

from editor import leases as editor_leases
from editor import operations
from shared import project_service
from shared import signals
from shared.errors import BridgeError
from host import native

_AXES = {f"transform.{part}.{i}": (part, i) for part in ("position", "scale") for i in range(3)}
_AXES.update({f"transform.rotation.{k}": ("rotation", k) for k in ("pitch", "yaw", "roll")})


@dataclass(frozen=True)
class Change:
    actor: int
    guid: str
    prop: str
    expected: object
    value: object

    @property
    def scope(self):
        return self.actor, self.prop.split(".")[0]


@dataclass
class Group:
    transaction: str
    owner: tuple
    changes: list[Change]
    ticket: str | None
    undone: bool = False


_session = None
_history: list[Group] = []


def _invalid(message="无效的场景修改"):
    raise BridgeError("INVALID_ARGUMENT", message)


def _normalize(prop, value):
    if prop == "visible" and type(value) is bool:
        return value
    if prop == "name" and isinstance(value, str) and len(value) <= 128 and value.strip() and "\x00" not in value:
        return value
    if prop in _AXES and type(value) in (float, int):
        try:
            result = unpack("f", pack("f", float(value)))[0]
            if isfinite(result):
                return result
        except OverflowError:
            pass
    _invalid()


def _validate(commands):
    if not isinstance(commands, list) or not 1 <= len(commands) <= 32:
        _invalid("场景事务需包含 1 至 32 项修改")
    changes = []
    seen = set()
    for cmd in commands:
        if not isinstance(cmd, dict) or cmd.get("kind") != "actor.set":
            _invalid()
        actor, guid, prop = cmd.get("actor"), cmd.get("guid"), cmd.get("property")
        if (type(actor) is not int or not 0 <= actor < 2**53 or not isinstance(guid, str)
                or not guid.strip() or len(guid) > 128 or not isinstance(prop, str)):
            _invalid()
        if (actor, prop) in seen:
            _invalid("同一属性不能重复修改")
        seen.add((actor, prop))
        before = _normalize(prop, cmd.get("expected"))
        after = _normalize(prop, cmd.get("value"))
        if before == after:
            _invalid("修改前后值相同")
        changes.append(Change(actor, guid, prop, before, after))
    return changes


def _read(value, prop):
    if prop not in _AXES:
        return value
    part, axis = _AXES[prop]
    return getattr(getattr(value, part), axis if isinstance(axis, str) else "xyz"[axis])


def _patch(current, changes):
    if changes[0].prop not in _AXES:
        return changes[0].value
    # Native nested values can be detached copies, so assign the full vector back.
    for change in changes:
        part, axis = _AXES[change.prop]
        sub = getattr(current, part)
        if part == "rotation":
            setattr(sub, axis, change.value)
        else:
            coords = [sub.x, sub.y, sub.z]
            coords[axis] = change.value
            sub = native.require().vec3(*coords)
        setattr(current, part, sub)
    return current


def _verify(world, changes):
    first = changes[0]
    actor = world.actor_by_id(first.actor)
    if actor is None or any(actor.guid != c.guid for c in changes):
        raise BridgeError("CONFLICT", f"Actor #{first.actor} 已移除或身份已变化")
    current = getattr(actor, first.scope[1])
    for change in changes:
        actual = _normalize(change.prop, _read(current, change.prop))
        if actual != change.expected:
            raise BridgeError("CONFLICT", f"Actor #{change.actor} 的 {change.prop} 已变化")
    return actor, current


def _reverse(changes):
    return [replace(c, expected=c.value, value=c.expected) for c in reversed(changes)]


def _grouped(changes):
    grouped = {}
    for change in changes:
        grouped.setdefault(change.scope, []).append(change)
    return grouped


def preflight(context, changes, keys):
    """Reject stale fields and active writers before a mixed task touches the archive."""
    grouped = _grouped(changes)
    editor_leases.check_actor_batch(context, grouped, keys)
    world = native.require().scene.get(context.scene_handle)
    for fields in grouped.values():
        _verify(world, fields)


def _apply(context, changes, keys, action, related=None):
    grouped = _grouped(changes)
    target = {"documentId": context.scene_handle}
    world = native.require().scene.get(context.scene_handle)
    written = []
    try:
        with editor_leases.actor_batch(context, grouped, keys) as ids:
            for fields in grouped.values():
                _verify(world, fields)
            try:
                for (_, root), fields in grouped.items():
                    actor, current = _verify(world, fields)
                    setattr(actor, root, _patch(current, fields))
                    written.append(fields)
            except Exception as error:
                failed = []
                for fields in reversed(written):
                    reverse = _reverse(fields)
                    try:
                        actor, current = _verify(world, reverse)
                        setattr(actor, fields[0].scope[1], _patch(current, reverse))
                    except Exception:
                        failed.append({"objectId": fields[0].actor, "property": fields[0].scope[1]})
                if failed:
                    raise BridgeError("SERVICE_FAILED", "部分属性无法安全恢复，请刷新并核对场景",
                                      {"unrestored": failed}) from error
                raise
            for c in changes:
                operations.record(context, "scene", action,
                                  dict(target, objectId=c.actor, guid=c.guid, property=c.prop),
                                  before=c.expected, after=c.value, status="queued", editId=ids[c.scope],
                                  relatedTransactionId=related)
    except Exception as error:
        operations.record(context, "scene", "scene.rollback" if written else "scene.refused", target,
                          status="conflict" if getattr(error, "code", None) == "CONFLICT" else "failed",
                          relatedTransactionId=related, writes=len(written),
                          unrestored=(getattr(error, "details", None) or {}).get("unrestored", []))
        if isinstance(error, BridgeError):
            raise
        raise BridgeError("SERVICE_FAILED", f"场景写入失败：{error}") from error


def _context(payload):
    global _session
    context = project_service.operation_session()
    origin = signals.current_origin()
    if (not context or payload.get("session") != context.token
            or payload.get("scene") != context.scene_handle or not origin or not origin.client_id
            or origin.client_id == "mcp-unidentified"):
        raise BridgeError("CONFLICT", "存档、场景或连接已变化")
    if _session != context.token:
        _history.clear()
        _session = context.token
    return context, origin, origin.participant


def commit(payload, keys=None):
    with project_service.project_access():
        context, origin, owner = _context(payload)
        changes = _validate(payload.get("commands"))
        task = payload.get("taskId")
        if task is not None and (not isinstance(task, str) or not task.strip() or len(task) > 128):
            _invalid()
        transaction = uuid4().hex
        with signals.operation_scope(replace(origin, transaction_id=transaction, task_id=origin.task_id or task)):
            _apply(context, changes, keys, "agent.property")
            operations.record(context, "project", "agent.applied",
                              {"documentId": context.scene_handle, "objectId": task or transaction},
                              after={"count": len(changes)})
        _history[:] = [g for g in _history if not (g.owner == owner and g.undone)]
        ticket = origin.history_ticket()
        _history.append(Group(transaction, owner, changes, ticket))
        del _history[:-100]
        return {"transactionId": transaction, "count": len(changes), "queued": True,
                **({"historyKey": ticket} if ticket else {})}


def history(payload, keys=None, ticket=None):
    with project_service.project_access():
        context, origin, _ = _context(payload)
        redo = payload.get("redo", False)
        if type(redo) is not bool:
            _invalid()
        group = next((g for g in _history if g.transaction == payload.get("transactionId")), None)
        if not group or group.undone != redo:
            raise BridgeError("CONFLICT", "场景事务已失效或撤销状态已变化")
        if not origin.can_replay(group.owner, group.ticket, ticket):
            raise BridgeError("CONFLICT", "不能撤销其他用户或 Agent 的修改")
        changes = group.changes if redo else _reverse(group.changes)
        with signals.operation_scope(replace(origin, transaction_id=uuid4().hex)):
            _apply(context, changes, keys, "property.redo" if redo else "property.undo", group.transaction)
        group.undone = not redo
        return {"transactionId": group.transaction, "count": len(changes), "queued": True}


signals.register("editor.scene_commit", commit)
signals.register("editor.scene_history", history)
