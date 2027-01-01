"""Project lifecycle for v2 project.json archives."""

from pathlib import Path
import tempfile
import time

from .arguments import require_keys
from .errors import ArchiveParseError
from . import project_v2
from shared.errors import BridgeError


def _project_root(path) -> Path:
    root = Path(path).expanduser().resolve()
    if root.is_file():
        root = root.parent
    if not project_v2.is_project(root):
        raise ArchiveParseError(
            "UNSUPPORTED_PROJECT_FORMAT",
            "Expected a v2 project.json project",
            path=str(root),
        )
    return root


def project_info(request):
    require_keys(request, required=("path",), optional=("archive_session", "project_path"))
    try:
        return project_v2.project_info(_project_root(request["path"]))
    except ArchiveParseError as error:
        raise BridgeError("INVALID_PROJECT_PATH", str(error)) from error
    except (OSError, ValueError) as error:
        raise BridgeError("INVALID_PROJECT_PATH", str(error)) from error


def create_project_in(request):
    """Create a project in a fresh directory under a base directory."""
    require_keys(request, required=("base_dir", "dir_stem"),
                 optional=("display_base", "archive_session", "project_path"))
    base = Path(request["base_dir"])
    stem = request["dir_stem"]
    display_base = request.get("display_base") or stem
    base.mkdir(parents=True, exist_ok=True)
    template = {key: value for key, value in request.items()
                if key not in {"base_dir", "dir_stem", "display_base"}}
    for index in range(1, 1000):
        target = base / f"{stem}_{index}"
        if target.exists():
            continue
        payload = {**template, "path": str(target), "name": f"{display_base}_{index}"}
        try:
            created = create_project(payload)
        except FileExistsError:
            continue
        return {**created, "name": payload["name"], "project_path": str(target),
                "base_dir": str(base)}
    raise RuntimeError(f"could not allocate a project directory for {stem} under {base}")


def create_project(request):
    require_keys(request, required=("path", "name"),
                 optional=("archive_session", "project_path"))
    target = Path(request["path"]).resolve()
    if target.exists():
        raise FileExistsError(str(target))
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".creating-", dir=target.parent) as tmp:
        staged = Path(tmp) / "project"
        staged.mkdir(parents=True)
        project_v2.write_project(staged, request["name"] or target.name)
        # Keep publication atomic when Windows briefly holds the staged directory.
        for attempt in range(6):
            try:
                staged.rename(target)
                break
            except OSError as error:
                if (getattr(error, "winerror", None) not in {5, 32, 33}
                        or target.exists() or attempt == 5):
                    raise
                time.sleep(0.025 * 2 ** attempt)
    return {"path": str(target)}


def update_metadata(request):
    require_keys(request, required=("path", "settings"),
                 optional=("archive_session", "project_path"))
    root = _project_root(request["path"])
    fields = {k: v.strip() for k, v in request["settings"].items()
              if k == "name" and isinstance(v, str) and v.strip()}
    if "name" in fields:
        return project_v2.rename_project(root, fields["name"])
    return project_v2.project_info(root)


def validate_project(request):
    require_keys(request, required=("path",),
                 optional=("references", "verify_hashes", "archive_session", "project_path"))
    try:
        return project_v2.validate_project(_project_root(request["path"]))
    except ArchiveParseError as exc:
        return {"ok": False, "status": "invalid", "path": str(request["path"]),
                "assetCount": 0, "totalBytes": 0,
                "diagnostics": [exc.to_diagnostic()], "references": []}
