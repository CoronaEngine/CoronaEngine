"""Project conversations with offline, embedded model and paired MCP recipients."""
from dataclasses import replace
from hashlib import sha256
import json
import os
import re
import secrets
import time
import threading
from uuid import uuid4

from editor import agent as runtime, model_settings, operations
from shared.errors import BridgeError
from shared import project_service
from shared import signals

BUILTIN = "教学助手"
# Pairing credentials and presence expire when the open project changes.
_session = None
_pairs = {}
_job = None
_proposal = None
_workers = threading.BoundedSemaphore(2)


def _check(value, message):
    if not value:
        raise BridgeError("INVALID_ARGUMENT", message)


def _open(payload):
    global _session, _job, _proposal
    ctx = operations._context(payload)
    if ctx.token != _session:
        if _job:
            _job["stop"].set()
        _job = _proposal = None
        _pairs.clear()
        _session = ctx.token
    path = ctx.root / "logs" / "assistant.json"
    _check(path.resolve() == ctx.root.resolve() / "logs" / "assistant.json", "聊天记录路径无效")
    if not path.exists():
        data = {"agents": [BUILTIN], "messages": [], "summary": {}, "revision": 0}
    else:
        data = json.loads(path.read_text(encoding="utf-8"))
    # A pending model request cannot survive a process restart or project switch.
    stale = [m for m in _thread(data, runtime.NAME) if m.get("status") == "pending"
             and (not _job or _job["id"] != m["id"])]
    if stale:
        for row in stale:
            row["status"] = "cancelled"
        _save(path, data)
    return ctx, path, data


def _save(path, data):
    data["revision"] += 1
    path.parent.mkdir(exist_ok=True)
    tmp = path.with_name(uuid4().hex + ".tmp")
    try:
        with tmp.open("x", encoding="utf-8") as out:
            json.dump(data, out, ensure_ascii=False, allow_nan=False)
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def _text(value, limit=4000):
    _check(isinstance(value, str) and 0 < len(value.strip()) <= limit, "消息为空或过长")
    return value.strip()


def _message(agent, role, text, **extra):
    return dict(id=uuid4().hex, agent=agent, role=role, text=_text(text),
                time=time.time_ns() // 1000000, **extra)


def _thread(data, agent):
    return [row for row in data["messages"] if row["agent"] == agent]


def _state(data, after=None):
    from host import mcp
    now = time.monotonic()
    presence = {a: ("online" if now - pair["seen"] < 60 else "waiting") for a, pair in _pairs.items()}
    agents = [BUILTIN, runtime.NAME] + [a for a in data["agents"] if a not in (BUILTIN, runtime.NAME)]
    state = dict(revision=data["revision"], agents=agents, presence=presence,
                 mcp=mcp.status()["phase"] in ("on", "stdio"))
    state["modelConfig"] = model_settings.public()
    state["running"] = _job and dict(id=_job["id"], tool=_job["tool"])
    state["suggestion"] = _proposal
    if after != data["revision"]:
        state["messages"] = [{k: row[k] for k in ("id", "agent", "role", "text", "time", "status", "replyTo")
                              if k in row} for row in data["messages"]]
        state["summary"] = data["summary"]
    return state


def _history(data, agent, rows, end=None):
    summary = data["summary"].get(agent, {})
    start = next((i + 1 for i, m in enumerate(rows) if m["id"] == summary.get("through")), 0)
    return dict(summary=summary.get("text", ""),
                recent=[{"role": m["role"], "text": m["text"][:800]} for m in rows[start:end][-8:]
                        if agent != runtime.NAME or m.get("status") not in ("cancelled", "failed")])


def _generate(session, job, model, question, history, snapshot):
    global _job, _proposal

    def progress(tool):
        with project_service.project_access():
            current = project_service.operation_session()
            if not current or current.token != session:
                job["stop"].set()
            job["tool"] = tool

    try:
        failed = False
        try:
            result = runtime.run(model, question, history, snapshot, job["stop"], progress)
            if result is None:
                return
            answer, commands = result
            json.dumps(result, ensure_ascii=False, allow_nan=False).encode()
        except Exception as exc:
            failed = True
            answer = str(exc) if isinstance(exc, runtime.AgentError) else "模型响应无效，请检查 Chat Completions 服务和当前选择"
            commands = []
        with project_service.project_access():
            if _job is not job or job["stop"].is_set():
                return
            try:
                ctx, path, data = _open({"session": session})
            except BridgeError:
                return
            task = next((m for m in _thread(data, runtime.NAME)
                         if m["id"] == job["id"] and m.get("status") == "pending"), None)
            if not task:
                return
            task["status"] = "failed" if failed else "done"
            reply = _message(runtime.NAME, "assistant", answer, replyTo=task["id"])
            data["messages"].append(reply)
            _save(path, data)
            if commands:
                _proposal = dict(message=reply["id"], task=dict(id="assistant-model-" + task["id"],
                    sceneId=ctx.scene_handle, projectEpoch=snapshot["projectEpoch"], commands=commands))
            operations.record(ctx, "project", "assistant.reply", {"documentId": ctx.scene_handle,
                              "objectId": task["id"]}, source="builtin-ai", after={"agent": runtime.NAME})
    finally:
        with project_service.project_access():
            if _job is job:
                _job = None
        _workers.release()


def _start(ctx, path, data, message, rows, payload):
    global _job, _proposal
    _check(not _job, "请等待当前任务完成或取消")
    model = replace(model_settings.current(), model=_text(payload.get("model"), 256))
    snapshot = payload.get("context")
    _check(isinstance(snapshot, dict) and snapshot.get("sceneId") == ctx.scene_handle
           and type(snapshot.get("projectEpoch")) is int and len(json.dumps(snapshot, ensure_ascii=False)) <= 32000,
           "场景已切换或上下文过长")
    history = _history(data, runtime.NAME, rows)
    job = dict(id=message["id"], stop=threading.Event(), tool=None)
    worker = threading.Thread(target=_generate, name="corona-agent", daemon=True,
                              args=(ctx.token, job, model, message["text"], history, snapshot))
    _check(_workers.acquire(blocking=False), "上次请求仍在退出，请稍后重试")
    try:
        message["status"] = "pending"
        data["messages"].append(message)
        _save(path, data)
        _job = job
        _proposal = None
        worker.start()
    except Exception:
        _job = None
        _workers.release()
        raise


def chat(payload):
    global _job, _proposal
    with project_service.project_access():
        ctx, path, data = _open(payload)
        action = payload.get("action", "read")
        agent = payload.get("agent", BUILTIN)
        if action == "modelSettings":
            _check(agent == runtime.NAME, "请选择内置模型")
            return runtime.configure(payload)
        if action == "read":
            return _state(data, payload.get("revision"))
        if agent == runtime.NAME:
            _check(action in ("send", "compact", "cancel", "dismiss"), "内置模型不能配对或移除")
        if action == "pair":
            _check(isinstance(agent, str) and re.fullmatch(r"[\w-]{1,32}", agent), "名称限 1–32 个中文、字母、数字、下划线或短横线")
            if agent not in data["agents"]:
                _check(len(data["agents"]) < 17, "最多添加 16 个 Agent")
                data["agents"].append(agent)
                _save(path, data)
            key = secrets.token_urlsafe(24)
            _pairs[agent] = dict(digest=sha256(key.encode()).digest(), seen=float("-inf"))
            return dict(_state(data), key=key)
        _check(agent == runtime.NAME or agent in data["agents"], "Agent 不存在")
        rows = _thread(data, agent)
        if action == "dismiss" and agent == runtime.NAME:
            if _proposal and _proposal["message"] == payload.get("id"):
                _proposal = None
            return _state(data)
        if action == "send" and agent == runtime.NAME:
            message = _message(agent, "user", payload.get("text"))
            _start(ctx, path, data, message, rows, payload)
            operations.record(ctx, "project", "assistant.assign", {"documentId": ctx.scene_handle,
                              "objectId": message["id"]}, after={"agent": agent})
            return _state(data)
        if action == "remove":
            _pairs.pop(agent, None)
            if agent != BUILTIN:
                data["agents"].remove(agent)
            for row in rows:
                if row.get("status") == "pending":
                    row["status"] = "cancelled"
                    row.pop("context", None)
        elif action == "compact":
            _check(rows, "还没有对话")
            # Extractive summary, with a cursor. Never discard searchable history.
            data["summary"][agent] = dict(through=rows[-1]["id"], text="\n".join(
                ("我" if m["role"] == "user" else agent) + " · " + m["text"][:96] for m in rows[-10:]))
        elif action == "send":
            external = agent in _pairs
            _check(external or agent == BUILTIN, "请先为该 Agent 获取配对码")
            message = _message(agent, "user", payload.get("text"))
            if external:
                _check(not payload.get("answer"), "助手连接已更改，请确认接收方后重新发送")
                context = payload.get("context", {})
                _check(isinstance(context, dict) and len(json.dumps(context, ensure_ascii=False)) <= 12000,
                       "任务上下文过长")
                _check(sum(m.get("status") == "pending" for m in rows) < 16, "待回复任务过多")
                message.update(status="pending", context=context)
            else:
                _check(payload.get("answer"), "助手已断开，请重新发送")
            data["messages"].append(message)
            if not external:
                data["messages"].append(_message(agent, "assistant", payload["answer"], replyTo=message["id"]))
        elif action == "cancel":
            task = next((m for m in rows if m["id"] == payload.get("id") and m.get("status") == "pending"), None)
            _check(task, "任务已经结束")
            if agent == runtime.NAME and _job and _job["id"] == task["id"]:
                _job["stop"].set()
                _job = None
            task["status"] = "cancelled"
            task.pop("context", None)
        else:
            raise BridgeError("INVALID_ARGUMENT", "未知对话操作")
        _save(path, data)
        if action == "send":
            operations.record(ctx, "project", "assistant.assign", {"documentId": ctx.scene_handle,
                              "objectId": message["id"]}, after={"agent": agent})
        return _state(data)


def disconnect_agents():
    """A stopped listener has no connected clients. Keep session-local pairing keys."""
    with project_service.project_access():
        for pair in _pairs.values():
            pair["seen"] = float("-inf")
            pair.pop("client", None)


def paired_name(session, client_id):
    # A display label only. Never grant permissions or issue leases based on a chat alias.
    if _session == session:
        names = [name for name, pair in _pairs.items() if pair.get("client") == client_id]
        if len(names) == 1:
            return names[0]
    return None


def exchange(session, agent, key, task_id=None, reply=None):
    """Poll or reply under the same project lock used for editor writes."""
    with project_service.project_access():
        ctx, path, data = _open({"session": session})
        pair = _pairs.get(agent)
        if not pair or not secrets.compare_digest(pair["digest"], sha256(key.encode()).digest()):
            raise BridgeError("CONFLICT", "请检查 Agent 名称及当前项目配对码")
        pair["seen"] = time.monotonic()
        origin = signals.current_origin()
        if origin and not origin.stateless and origin.client_id != "mcp-unidentified":
            pair["client"] = origin.client_id
        rows = _thread(data, agent)
        if task_id is not None or reply is not None:
            item = next((m for m in rows if m["id"] == task_id and m.get("status") == "pending"), None)
            _check(item, "任务已完成或取消")
            message = _message(agent, "assistant", reply, replyTo=task_id)
            item["status"] = "done"
            item.pop("context", None)
            data["messages"].append(message)
            _save(path, data)
            operations.record(ctx, "project", "assistant.reply", {"documentId": ctx.scene_handle,
                              "objectId": task_id}, after={"agent": agent})
            return {"accepted": True}
        pending = [m for m in rows if m.get("status") == "pending"]
        end = rows.index(pending[0]) if pending else len(rows)
        return dict(tasks=pending, **_history(data, agent, rows, end))


signals.register("editor.chat", chat)
