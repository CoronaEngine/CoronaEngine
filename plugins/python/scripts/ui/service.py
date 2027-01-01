"""Project UI documents: load, compile, and save through editor signals.

The service owns the two files under ``ui/``: the JSON document is the source
and ``index.html`` is the compiler output. Saving checks the page's hash first
so a hand-written page is never replaced without the caller asking for it.
"""
from __future__ import annotations

import hashlib
import json
import logging
from editor import operations
from editor import transactions
from pathlib import Path

from shared import project_service
from shared import signals
from ui import catalog as ui_catalog
from ui import codegen as ui_codegen
from archive.portable import atomic_replace
from shared.errors import BridgeError

FOLDER = "ui"
DOCUMENT_FILE = "ui.json"
PAGE_FILE = "index.html"

_log = logging.getLogger(__name__)


def _root():
    root = project_service.project_root()
    if root is None:
        raise BridgeError("NO_ACTIVE_PROJECT", "No project is open")
    return Path(root)


def _paths(root):
    folder = root / FOLDER
    return folder, folder / DOCUMENT_FILE, folder / PAGE_FILE


def _document_error(error):
    return BridgeError("INVALID_ARGUMENT", str(error), details={"path": error.path})


def _validate(document):
    try:
        ui_codegen.validate_document(document)
    except ui_codegen.DocumentError as error:
        raise _document_error(error) from error


def _read_document(path):
    """Return (document without generated, generated metadata or None)."""
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise BridgeError("INVALID_ARGUMENT", f"Cannot read ui/ui.json: {error}") from error
    if not isinstance(raw, dict):
        raise BridgeError("INVALID_ARGUMENT", "ui/ui.json must contain an object")
    generated = raw.get("generated")
    raw = dict(raw)
    raw.pop("generated", None)
    _validate(raw)
    return raw, generated if isinstance(generated, dict) else None


def _stored_hash(generated):
    if not isinstance(generated, dict):
        return None
    value = generated.get("sha256")
    return value if isinstance(value, str) and value else None


def _file_hash(path, failure_code="SAVE_FAILED"):
    try:
        return hashlib.sha256(path.read_bytes()).hexdigest()
    except OSError as error:
        raise BridgeError(failure_code, f"Cannot read ui/index.html: {error}") from error


def _revision(root, document):
    data = json.dumps([str(root), document], sort_keys=True, ensure_ascii=False)
    return hashlib.sha256(data.encode("utf-8")).hexdigest()


def load_document():
    with project_service.project_access():
        return _load_document()


def _load_document():
    root = _root()
    _, document_path, page_path = _paths(root)
    document_exists = document_path.is_file()
    page_exists = page_path.is_file()
    if document_exists:
        document, generated = _read_document(document_path)
        page_stale = (not page_exists) or _file_hash(
            page_path, "FILE_OPERATION_FAILED") != _stored_hash(generated)
        unmanaged = False
    else:
        document = None
        page_stale = False
        unmanaged = page_exists
    session = project_service.operation_session()
    return {
        "session": session.token if session else None,
        "document": document,
        "revision": _revision(root, document),
        "exists": document_exists,
        "unmanaged": unmanaged,
        "page_stale": page_stale,
        "project_url": root.resolve().as_uri() + "/",
    }


def render_document(payload):
    root = _root()
    if not isinstance(payload, dict):
        raise BridgeError("INVALID_ARGUMENT", "Render payload must be an object")
    document = payload.get("document")
    _validate(document)
    preview = payload.get("preview", False)
    if not isinstance(preview, bool):
        raise BridgeError("INVALID_ARGUMENT", "preview must be a boolean",
                          details={"path": "preview"})
    base_url = (root / FOLDER).resolve().as_uri() + "/"
    try:
        html = ui_codegen.compile_document(document, preview=preview, base_url=base_url)
    except ui_codegen.DocumentError as error:
        raise _document_error(error) from error
    return {"html": html}


@transactions.document_edit
def save_document(payload, *, source="user"):
    root = _root()
    if not isinstance(payload, dict):
        raise BridgeError("INVALID_ARGUMENT", "Save payload must be an object")
    overwrite = payload.get("overwrite_page", False)
    if not isinstance(overwrite, bool):
        raise BridgeError("INVALID_ARGUMENT", "overwrite_page must be a boolean",
                          details={"path": "overwrite_page"})
    document = payload.get("document")
    _validate(document)

    folder, document_path, page_path = _paths(root)
    document_exists = document_path.is_file()
    page_exists = page_path.is_file()
    if document_exists:
        previous, generated = _read_document(document_path)
        stored_hash = _stored_hash(generated)
    else:
        stored_hash = None
        previous = None

    session = project_service.operation_session()
    if "session" in payload and (not session or payload["session"] != session.token):
        raise BridgeError("CONFLICT", "Editor session has changed")
    revision = _revision(root, previous)
    if payload.get("revision", revision) != revision:
        operations.record(session, "ui", "save", {"documentId": "ui"}, source=source,
                          status="conflict", baseVersion=payload["revision"], resultVersion=revision)
        return {"saved": False, "reason": "document_modified", "revision": revision,
                "document": previous}

    if not overwrite:
        if not document_exists and page_exists:
            return {"saved": False, "requires_overwrite": True, "reason": "unmanaged_page"}
        if document_exists and page_exists and _file_hash(page_path) != stored_hash:
            return {"saved": False, "requires_overwrite": True, "reason": "page_modified"}

    try:
        html = ui_codegen.compile_document(document, preview=False)
    except ui_codegen.DocumentError as error:
        raise _document_error(error) from error
    page_bytes = html.encode("utf-8")
    digest = hashlib.sha256(page_bytes).hexdigest()
    saved_document = dict(document)
    saved_document["generated"] = {"file": PAGE_FILE, "sha256": digest}
    document_bytes = (
        json.dumps(saved_document, ensure_ascii=False, indent=2) + "\n"
    ).encode("utf-8")

    try:
        folder.mkdir(parents=True, exist_ok=True)
        transactions.write({page_path: page_bytes, document_path: document_bytes}, atomic_replace)
    except OSError as error:
        raise BridgeError("SAVE_FAILED", f"Cannot write ui files: {error}") from error
    _log.info("event=ui.saved folder=%s sha256=%s", folder, digest)
    version = _revision(root, document)
    transactions.committed(lambda: operations.record(
        session, "ui", "save", {"documentId": "ui"}, source=source,
        baseVersion=revision, resultVersion=version,
        changes=list(operations.changes(previous or {}, document))))
    return {"saved": True, "sha256": digest, "revision": version,
            "transactionId": signals.current_origin().transaction_id}


def _patch_widget(widget, changes):
    if not isinstance(changes, dict) or "id" in changes or "type" in changes:
        raise BridgeError("INVALID_ARGUMENT", "Widget properties must be an object without id or type")
    optional = ui_catalog.WIDGETS[widget["type"]]["optional"]
    for key, value in changes.items():
        if key in ("rect", "style") and isinstance(value, dict):
            widget[key].update(value)
        elif key in optional and value is None:
            widget.pop(key, None)
        else:
            widget[key] = value


@transactions.document_edit
def edit_widget(session, revision, action, *, widget_type=None, widget_id=None, screen_id=None, changes=None):
    """Read, patch and save under the same project lock and undo transaction."""
    current = _load_document()
    if session != current["session"] or revision != current["revision"]:
        raise BridgeError("CONFLICT", "UI session or revision changed. Read ui_load again.")
    document = current["document"] or ui_catalog.default_document()
    screens = document["screens"]
    if action == "create":
        if widget_type not in ui_catalog.WIDGETS:
            raise BridgeError("INVALID_ARGUMENT", "Unknown widget type. See ui_get_schema.")
        if screen_id is None:
            if len(screens) != 1:
                raise BridgeError("INVALID_ARGUMENT", "Specify screen_id for a multi-screen UI")
            screen = screens[0]
        else:
            screen = next((s for s in screens if s["id"] == screen_id), None)
            if screen is None:
                raise BridgeError("INVALID_ARGUMENT", "Unknown screen_id")
        widget = ui_catalog.create_widget(widget_type)
        _patch_widget(widget, {} if changes is None else changes)
        screen["widgets"].append(widget)
    else:
        match = next(((s, w) for s in screens for w in s["widgets"] if w["id"] == widget_id), None)
        if match is None:
            raise BridgeError("INVALID_ARGUMENT", "Unknown widget_id")
        screen, widget = match
        if action == "update":
            _patch_widget(widget, changes)
        elif action == "delete":
            screen["widgets"].remove(widget)
        else:
            raise BridgeError("INVALID_ARGUMENT", "Unknown widget operation")
    result = save_document(dict(document=document, session=session, revision=revision),
                           source="external-agent")
    if result["saved"]:
        result.update(screen_id=screen["id"], widget_id=widget["id"])
        if action != "delete":
            result["widget"] = widget
    return result


signals.register("ui.load", lambda payload: dict(load_document(), schema=ui_catalog.describe()))
signals.register("ui.render", lambda payload: render_document(payload))
signals.register("ui.save", lambda payload: save_document(payload))
