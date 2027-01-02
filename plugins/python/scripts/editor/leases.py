"""Session-scoped edit leases. All transitions use the same lock as project writes."""
from contextlib import contextmanager
from dataclasses import dataclass, replace
from time import monotonic
from uuid import uuid4

from shared import project_service
from shared import signals
from shared.errors import BridgeError

TTL = 30


@dataclass
class Lease:
    origin: signals.OperationOrigin
    domain: str
    target: dict
    deadline: float
    edit_id: str


_active: dict[str, Lease] = {}
_session = None


def _event(context, lease, action):
    from editor import operations as editor_operations
    with signals.operation_scope(lease.origin):
        editor_operations.record(context, lease.domain, "edit." + action, lease.target,
                                 status="lifecycle", editId=lease.edit_id)


def _refresh(session=None):
    global _session
    context = project_service.operation_session()
    if not context or (session is not None and context.token != session):
        raise BridgeError("CONFLICT", "存档已切换，请重新读取")
    if _session != context.token:
        _active.clear()
        _session = context.token
    now = monotonic()
    for key, item in list(_active.items()):
        if now >= item.deadline:
            _event(context, _active.pop(key), "expired")
    return context


def cleanup(client=None, *, closing=False, external=False):
    if not _active:
        return
    with project_service.project_access():
        if not _active or not project_service.operation_session():
            return
        context = _refresh()
        for key, item in list(_active.items()):
            if closing or client == item.origin.client_id or (external and item.origin.source == "external-agent"):
                _event(context, _active.pop(key), "cancel")


def _target(context, domain, target):
    if not isinstance(target, dict):
        raise BridgeError("INVALID_ARGUMENT", "需要编辑目标")
    doc = target.get("documentId")
    if domain == "ui" and doc == "ui":
        return {"documentId": "ui"}
    if domain == "blueprint":
        from blueprint.service import _blueprint_id
        return {"documentId": _blueprint_id(doc)}
    if domain == "scene" and type(doc) is int and doc == context.scene_handle:
        kind = target.get("kind", "actor")
        actor = target.get("objectId")
        prop = target.get("property")
        if kind in ("environment", "assets", "audio", "scenes"):
            return {"documentId": doc, "kind": kind}
        if kind == "camera" and (actor is None or type(actor) is int and actor >= 0):
            # Activation, creation and deletion affect the camera collection.
            return {"documentId": doc, "kind": kind, **({"objectId": actor} if actor is not None else {})}
        if kind == "scene" and actor is None and prop is None:
            return {"documentId": doc, "kind": "scene"}
        if kind != "actor":
            raise BridgeError("INVALID_ARGUMENT", "未知编辑目标类型")
        if type(actor) is int and actor >= 0 and (prop is None or
                isinstance(prop, str) and prop and prop.split(".")[0].isidentifier()):
            # Reflection writes compound properties (including TRS) as a whole.
            return {"documentId": doc, "kind": "actor", "objectId": actor,
                    **({"property": prop.split(".")[0]} if prop else {})}
    raise BridgeError("INVALID_ARGUMENT", "无效的编辑范围")


def _owner(origin):
    return origin.client_id, origin.user_id, origin.agent_id, origin.source


def resume_stateless(origin, keys):
    # Modern anonymous MCP requests have a new transport ID on every call.
    # Only the private capability returned by begin can resume that lease.
    # Never allow this path to assume a UI, harness or authenticated identity.
    if not keys or not keys[0] or origin.user_id or origin.agent_id:
        return origin
    with project_service.project_access():
        first = _active.get(keys[0])
        if first and first.origin.stateless and not first.origin.user_id and not first.origin.agent_id:
            return replace(origin, client_id=first.origin.client_id)
    return origin


def _owned(key):
    origin = signals.current_origin()
    item = _active.get(key) if isinstance(key, str) else None
    # A multi-document request may contain capabilities minted by separate
    # stateless calls. Validate each one without relaxing identified ownership.
    if item and origin and origin.stateless and item.origin.stateless and (
            origin.source == item.origin.source == "external-agent" and
            not any((origin.user_id, origin.agent_id, item.origin.user_id, item.origin.agent_id))):
        return item
    if not item or not origin or _owner(item.origin) != _owner(origin):
        raise BridgeError("CONFLICT", "编辑占用已过期或不属于此连接，请重新读取后申请")
    return item


def _check(context, domain, target, key=None):
    scope = _target(context, domain, target)
    if key is not None:
        item = _owned(key)
        if item.domain != domain or any(scope.get(k) != v for k, v in item.target.items()):
            raise BridgeError("CONFLICT", "写入超出申请的编辑范围")
        return item
    for item in _active.values():
        whole_scene = scope.get("kind") == "scene" or item.target.get("kind") == "scene"
        if not whole_scene and (item.domain != domain or any(
                scope[k] != item.target[k] for k in scope.keys() & item.target.keys())):
            continue
        from editor import operations as editor_operations
        editor_operations.record(context, domain, "edit.conflict", scope, status="conflict",
                                 blockedBy=item.edit_id)
        label = item.origin.agent_id or item.origin.user_id or item.origin.client_id[-8:]
        raise BridgeError("CONFLICT", f"{label} 正在编辑此目标，请等待对方完成后重试",
                          {"blockedBy": item.edit_id, "target": item.target})
    return None


def _begin(context, domain, target):
    origin = signals.current_origin()
    if not origin or not origin.client_id or origin.client_id == "mcp-unidentified":
        raise BridgeError("CONFLICT", "需要可识别的编辑连接")
    scope = _target(context, domain, target)
    _check(context, domain, scope)
    key = uuid4().hex
    item = Lease(origin, domain, scope, monotonic() + TTL, uuid4().hex)
    _active[key] = item
    _event(context, item, "begin")
    return key


def control(payload):
    with project_service.project_access():
        session = payload.get("session")
        if not isinstance(session, str):
            raise BridgeError("INVALID_ARGUMENT", "缺少存档会话")
        context = _refresh(session)
        action = payload.get("action")
        if action == "list":
            return [dict(domain=l.domain, target=l.target, editId=l.edit_id,
                         clientId=l.origin.client_id, agentId=l.origin.agent_id, userId=l.origin.user_id,
                         remainingMs=max(0, round((l.deadline - monotonic()) * 1000)))
                    for l in _active.values()]
        if action == "begin":
            key = _begin(context, payload.get("domain"), payload.get("target"))
            return {"leaseId": key, "editId": _active[key].edit_id,
                    "transactionId": _active[key].origin.transaction_id, "ttl": TTL}
        key = payload.get("leaseId")
        item = _owned(key)
        if action == "renew":
            item.deadline = monotonic() + TTL
            return {"ttl": TTL}
        if action not in ("end", "cancel"):
            raise BridgeError("INVALID_ARGUMENT", "未知编辑操作")
        _event(context, _active.pop(key), action)
        return True


@contextmanager
def scene_write(scene, scope, key=None):
    with project_service.project_access():
        context = project_service.operation_session()
        if not context or scene != context.scene_handle:
            if key is not None:
                raise BridgeError("CONFLICT", "存档已切换")
            yield
            return
        _refresh()
        target = {**scope, "documentId": scene}
        own = key is None
        if own:
            key = _begin(context, "scene", target)
        item = _check(context, "scene", target, key)
        try:
            with signals.operation_scope(replace(signals.current_origin(), edit_id=item.edit_id)):
                yield
        except BaseException:
            if own:
                _event(context, _active.pop(key), "cancel")
            raise
        else:
            if own:
                _event(context, _active.pop(key), "end")


def actor_write(scene, actor, prop, key=None):
    return scene_write(scene, {"objectId": actor, "property": prop}, key)


def check_animation(context, actor, key):
    # The project RPC accepts a GUID. Use the runtime's actor ID, not a client-provided ID.
    _refresh(context.token)
    _check(context, "scene", {"documentId": context.scene_handle, "objectId": actor,
                              "property": "animation"}, key)


def check_files(context, files):
    # Called under project_access, also for undo and redo. Both generated files
    # and source files belong to the same logical document.
    _refresh(context.token)
    origin = signals.current_origin()
    keys = origin.document_leases if origin else ()
    for path in files:
        relative = path.relative_to(context.root)
        if relative.parts[0] == "blueprints":
            domain, doc = "blueprint", path.stem
        else:
            domain, doc = "ui", "ui"
        key = next((k for k in keys if _owned(k).domain == domain and
                    _owned(k).target["documentId"] == doc), None)
        if keys and not key:
            raise BridgeError("CONFLICT", "提交包含未申请的文档")
        _check(context, domain, {"documentId": doc}, key)


@contextmanager
def document_scope(session, keys):
    with project_service.project_access():
        _refresh(session)
        for key in keys:
            if _owned(key).domain not in ("ui", "blueprint"):
                raise BridgeError("CONFLICT", "需要文档编辑占用")
        with signals.operation_scope(replace(signals.current_origin(), document_leases=tuple(keys))):
            yield


def document_ids(keys):
    return [_active[key].edit_id for key in keys if key in _active]


def record_scope(context, payload, edits):
    key = payload.get("leaseId")
    origin = signals.current_origin() or signals.OperationOrigin("runtime")
    if key is not None:
        _refresh(context.token)
        item = _owned(key)
        for edit in edits:
            if edit["domain"] == "project" and edit["action"] == "agent.applied":
                continue
            domain = edit["domain"]
            if domain == "asset" and edit["target"].get("kind") == "assets":
                domain = "scene"
            _check(context, domain, edit["target"], key)
        origin = replace(origin, edit_id=item.edit_id, transaction_id=item.origin.transaction_id)
    # Single-property edits are journaled alongside their agent.applied marker.
    for edit in edits:
        task = edit["target"].get("objectId")
        if (edit["domain"] == "project" and edit["action"] == "agent.applied"
                and isinstance(task, str) and task.startswith("assistant-model-") and len(task) <= 128):
            origin = replace(origin, task_id=origin.task_id or task)
            break
    return signals.operation_scope(origin)


project_service.set_before_close(lambda: cleanup(closing=True))
signals.register("editor.lease", control)


def check_actor_batch(context, scopes, keys=None):
    """Validate reservations without starting writes; caller holds project_access."""
    _refresh(context.token)
    supplied = {}
    if keys is not None:
        if not isinstance(keys, list) or not keys or len(keys) > 32:
            raise BridgeError("INVALID_ARGUMENT", "需要有效的编辑占用列表")
        for key in keys:
            item = _owned(key)
            if item.domain != "scene" or item.target.get("kind") != "actor":
                raise BridgeError("CONFLICT", "需要物体编辑占用")
            supplied[(item.target["objectId"], item.target.get("property"))] = key
    targets = {}
    for actor, field in sorted(scopes):
        target = {"documentId": context.scene_handle, "objectId": actor, "property": field}
        key = supplied.get((actor, field), supplied.get((actor, None)))
        if keys is not None and not key:
            raise BridgeError("CONFLICT", "事务包含未申请的物体属性")
        _check(context, "scene", target, key)
        targets[actor, field] = (target, key)
    return targets


@contextmanager
def actor_batch(context, scopes, keys=None):
    """Reserve every root field or none, under the project lock held through commit."""
    with project_service.project_access():
        targets = check_actor_batch(context, scopes, keys)
        temporary = []
        success = False
        try:
            ids = {}
            for field, (target, key) in targets.items():
                if key is None:
                    key = _begin(context, "scene", target)
                    temporary.append(key)
                ids[field] = _active[key].edit_id
            yield ids
            success = True
        finally:
            for key in reversed(temporary):
                _event(context, _active.pop(key), "end" if success else "cancel")
