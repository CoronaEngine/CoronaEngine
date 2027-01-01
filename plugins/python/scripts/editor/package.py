"""Background export of saved archive data. No SDK calls on the file worker."""
from datetime import datetime
import os
from pathlib import Path
import tempfile
import threading
from uuid import uuid4
from zipfile import ZipFile, ZIP_DEFLATED

from editor import operations
from shared.errors import BridgeError
from shared import project_service
from shared import signals

_lock = threading.Lock()
_job = None
_thread = None


def _exporter():
    try:
        import player_export as exporter  # Installed beside the editor services
    except ModuleNotFoundError as exc:
        if exc.name != "player_export":
            raise
        from build_tools import export_game as exporter
    return exporter


def _runtime():
    return Path(os.environ.get("CORONA_PLAYER_RUNTIME") or Path.cwd() / "PlayerRuntime").resolve()


def _stamp(files):
    return [(name, path.stat().st_size, path.stat().st_mtime_ns) for path, name in files]


def export(root, kind, logs, update):
    root = root.resolve()
    output = root / "exports"
    for entry in ("exports", "project.json", "game.json", "assets", "scenes", "blueprints", "ui"):
        if (root / entry).resolve() != root / entry:
            raise ValueError(f"打包路径不能为链接：{entry}")
    output.mkdir(exist_ok=True)
    name = f"{kind}-{datetime.now():%Y%m%d-%H%M%S}-{uuid4().hex[:6]}"
    destination = output / (name + ".zip")
    update(5, "检查存档")
    with tempfile.TemporaryDirectory(dir=output, prefix=".export-") as tmp:
        stage = Path(tmp)
        files = []
        if kind != "logs":
            exporter = _exporter()
            files = exporter._project_payload(root)
            if kind == "assets":
                files = [(p, n) for p, n in files if n.parts[0] == "assets"]
                if not files:
                    raise ValueError("存档中没有已保存的资产")
        before = _stamp(files)
        if kind == "game":
            runtime = _runtime()
            if not runtime.exists():
                raise ValueError(f"未找到 Player Runtime：{runtime}。请设置 CORONA_PLAYER_RUNTIME 后重启编辑器。")
            update(12, "校验启动场景并组装 Player")
            package = stage / name
            exporter.export_game(root, runtime, package)
            payload = [(p, p.relative_to(stage)) for p in package.rglob("*") if p.is_file()]
        else:
            payload = files.copy()
        if logs or kind == "logs":
            log = operations._path(root)
            if not log.is_file():
                raise ValueError("未找到 logs/operations.jsonl")
            payload.append((log, Path(name if kind == "game" else ".") / "logs/operations.jsonl"))
        archive = stage / "output.zip"
        with ZipFile(archive, "x", ZIP_DEFLATED, compresslevel=3) as target:
            for i, (source, relative) in enumerate(payload):
                if source.is_symlink() or source.resolve() != source:
                    raise ValueError(f"不能打包链接：{relative}")
                update(35 + int(62 * i / len(payload)), str(relative))
                target.write(source, relative.as_posix())
        if before != _stamp(files):
            raise ValueError("打包时存档发生变化，请重新保存后再试")
        update(99, "发布压缩包")
        archive.rename(destination)
    return str(destination)


def _run(ctx, job, kind, logs):
    def update(percent, detail):
        with _lock:
            job.update(percent=percent, detail=detail)
    try:
        path = export(ctx.root, kind, logs, update)
        result = dict(state="done", path=path, percent=100, detail="打包完成")
    except Exception as exc:
        result = dict(state="failed", error=str(exc)[:1200])
    with _lock:
        job.update(result)


def package(payload):
    global _job, _thread
    with project_service.project_access(), _lock:
        ctx = operations._context(payload)
        if payload.get("action") == "start":
            if _thread and _thread.is_alive():
                raise BridgeError("CONFLICT", "已有打包任务正在进行")
            kind = payload.get("kind")
            if kind not in ("assets", "game", "logs"):
                raise BridgeError("INVALID_ARGUMENT", "无效的导出类型")
            _job = dict(session=ctx.token, kind=kind, state="running", percent=1, detail="准备导出")
            _thread = threading.Thread(target=_run, args=(ctx, _job, kind, payload.get("logs") is True),
                                       name="CoronaArchiveExport", daemon=True)
            _thread.start()
            operations.record(ctx, "project", "export.start", {"documentId": ctx.scene_handle}, after=kind)
        if not _job or _job["session"] != ctx.token:
            return {"state": "idle", "runtime": _runtime().exists()}
        if _job["state"] != "running" and not _job.get("recorded"):
            operations.record(ctx, "project", "export." + _job["state"], {"documentId": ctx.scene_handle},
                              status="success" if _job["state"] == "done" else "error",
                              after=_job.get("error", _job["kind"]))
            _job["recorded"] = True
        return {**{k: v for k, v in _job.items() if k not in ("session", "recorded")}, "runtime": _runtime().exists()}


signals.register("editor.package", package)
