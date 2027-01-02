#!/usr/bin/env python3
"""Compose a Player Runtime with a validated game project.

The engine runtime is a CMake/CPack product (``package-player``); this tool does
not copy a build directory or compile C++. It verifies the project, copies only
its runtime payload, writes a manifest and launcher, and optionally creates a
ZIP that contains the package directory at its root.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import sys
import tempfile
import time
import zipfile
from pathlib import Path, PurePosixPath

_TOOLS_DIR = Path(__file__).resolve().parent
ROOT = _TOOLS_DIR.parent

RUNTIME_SCHEMA = "corona.runtime.manifest/1"
GAME_SCHEMA = "corona.game.manifest/1"
PROJECT_SCHEMA = "corona.project/1"
RUNTIME_PRODUCT = "CoronaEngine Player Runtime"

PROJECT_FILES = ("project.json", "game.json")
PROJECT_DIRS = ("scenes", "assets", "blueprints", "ui")
COMMON_RUNTIME_REQUIRED = ("runtime-manifest.json", "web/index.html")


class ExportError(RuntimeError):
    """A refusal the user can fix without a stack trace."""


def host_platform() -> str:
    """Return the runtime manifest platform label for the current host."""
    machine = platform.machine().lower()
    if machine in {"x86_64", "amd64"}:
        architecture = "x64"
    elif machine in {"arm64", "aarch64"}:
        architecture = "arm64"
    else:
        architecture = machine or "unknown"
    if sys.platform.startswith("win"):
        return "windows-x64"
    if sys.platform == "darwin":
        return f"macos-{architecture}"
    if sys.platform.startswith("linux"):
        return f"linux-{architecture}"
    raise ExportError(f"不支持的导出主机平台: {sys.platform}/{machine}")


def runtime_executable(platform_name: str | None = None) -> str:
    """Return the engine executable name used by a runtime platform."""
    platform = platform_name or host_platform()
    if platform.startswith("windows-"):
        return "corona_engine.exe"
    if platform.startswith("macos-"):
        return "corona_engine.app/Contents/MacOS/corona_engine"
    return "corona_engine"


def runtime_required(platform_name: str | None = None) -> tuple[str, ...]:
    return (runtime_executable(platform_name), *COMMON_RUNTIME_REQUIRED)


def _read_json(path: Path) -> dict:
    try:
        document = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as error:
        raise ExportError(f"无法读取 JSON 文件 {path}: {error}") from error
    if not isinstance(document, dict):
        raise ExportError(f"JSON 文件必须是对象: {path}")
    return document


def _legacy_plugins(platform_name: str) -> list[dict]:
    # Older v1 runtimes predate the plugins array. Only trusted, local
    # manifests may describe that layout. Never import code from a runtime.
    result = []
    suffix = ".dll" if platform_name.startswith("windows-") else ".so"
    bundled = Path(__file__).with_name("legacy-player.json")
    sources = [bundled] if bundled.is_file() else sorted((ROOT / "plugins").glob("*/plugin.json"))
    for path in sources:
        data = _read_json(path)
        if data.get("legacy_player") is True:
            player = dict(data["player"])
            if "legacy_required_files" in data:
                player["required_files"] = data["legacy_required_files"]
            result.append({
                "name": data["name"],
                "module": f"plugins/{data['name']}/{data['target']}{suffix}",
                "player": player,
            })
    return result


def _valid_version_part(text):
    digits = text.lstrip("0") or "0"
    return len(digits) <= 10 and int(digits) <= 4294967295


def _dependency_name(dep):
    # Both tools ship standalone. Match the numeric host grammar without loading DLLs.
    if isinstance(dep, str):
        return dep
    if (isinstance(dep, dict) and set(dep) == {"name", "version"}
            and isinstance(dep["name"], str) and isinstance(dep["version"], str)
            and re.fullmatch(r"(?:>=|<=|==|>|<|=)?[0-9]+(?:[.][0-9]+){0,2}", dep["version"])
            and all(_valid_version_part(n) for n in re.findall(r"[0-9]+", dep["version"]))):
        return dep["name"]
    return ""


def _validate_startup_plugins(runtime: Path, modules: dict[str, str], providers: set[str],
                              platform_name: str, legacy: bool) -> None:
    """Resolve the exported launch configuration without loading any native code."""
    config_path = runtime / "CoronaEngine.json"
    if legacy and not config_path.exists():
        return
    config = _read_json(config_path)
    # Keep the preflight in sync with read_startup_config. The host rejects
    # invalid sections before it attempts to load even the first plugin.
    unknown = set(config) - {"plugins", "display", "profiling"}
    if unknown:
        raise ExportError(f"CoronaEngine.json 存在未知配置项 {', '.join(sorted(unknown))}")
    display = config.get("display", {})
    if (not isinstance(display, dict) or set(display) - {"width", "height"}
            or any(type(value) is not int or not 320 <= value <= 16384 for value in display.values())):
        raise ExportError("CoronaEngine.json 的 display 配置无效")
    profiling = config.get("profiling", {})
    if (not isinstance(profiling, dict) or set(profiling) - {"switch_profile"}
            or not isinstance(profiling.get("switch_profile", False), bool)):
        raise ExportError("CoronaEngine.json 的 profiling 配置无效")
    entries = config.get("plugins")
    if not isinstance(entries, list):
        raise ExportError("CoronaEngine.json 缺少 plugins 数组")

    windows = platform_name.startswith("windows-")
    suffixes = (".dll",) if windows else ((".dylib", ".so") if platform_name.startswith("macos-") else (".so",))

    def matches_module(name: str, path: str) -> bool:
        relative = PurePosixPath(path.replace("\\", "/") if windows else path)
        if relative.is_absolute() or ".." in relative.parts or ":" in path or "\0" in path:
            return False
        candidates = [relative.as_posix()]
        if not relative.suffix:
            candidates.extend(relative.as_posix() + ext for ext in suffixes)
        actual = next((p for p in candidates if (runtime / p).is_file()), None)
        if not actual:
            return False
        expected = modules.get(name)
        if not expected:
            return legacy  # Old manifests did not enumerate auxiliary modules.
        return actual.casefold() == expected.casefold() if windows else actual == expected

    seen = set()
    enabled = {}
    required = set()
    failures = {}
    for index, item in enumerate(entries):
        label = f"CoronaEngine.json plugins[{index}]"
        if not isinstance(item, dict) or set(item) - {"name", "path", "enabled", "required", "dependencies", "options"}:
            raise ExportError(f"{label} 插件配置无效")
        name, path = item.get("name"), item.get("path")
        deps = item.get("dependencies", [])
        if (not isinstance(name, str) or not name or name in seen
                or not isinstance(path, str) or not path
                or not isinstance(item.get("options", {}), dict)
                or not isinstance(item.get("enabled", True), bool)
                or not isinstance(item.get("required", True), bool)
                or not isinstance(deps, list) or not all(_dependency_name(d) for d in deps)):
            raise ExportError(f"{label} 插件名称重复或字段无效")
        seen.add(name)
        if not item.get("enabled", True):
            continue
        deps = list(map(_dependency_name, deps))
        if len(deps) != len(set(deps)):
            raise ExportError(f"{label} 插件 {name} 重复声明依赖")
        enabled[name] = set(deps)
        if item.get("required", True):
            required.add(name)
        if not matches_module(name, path):
            failures[name] = f"模块缺失或与清单不匹配 ({path})"

    # Only reachable, usable modules satisfy a dependency. Optional failed
    # branches, including cycles, need not prevent an independent game running.
    ready = set()
    while batch := {name for name, deps in enabled.items()
                    if name not in failures and name not in ready and deps <= ready}:
        ready.update(batch)
    if required - ready or not providers.intersection(ready):
        reasons = []
        for name, deps in enabled.items():
            if name not in ready:
                reason = failures.get(name) or "依赖不可用或成环 " + ", ".join(sorted(deps - ready))
                reasons.append(f"{name}: {reason}")
        if not providers.intersection(ready):
            reasons.append(f"没有启用可运行 {PROJECT_SCHEMA} 的插件 ({', '.join(sorted(providers))})")
        raise ExportError("CoronaEngine.json " + "；".join(reasons))


def _validate_plugin_payload(runtime: Path, manifest: dict, platform_name: str) -> None:
    plugins = manifest["plugins"] if "plugins" in manifest else _legacy_plugins(platform_name)
    if not isinstance(plugins, list):
        raise ExportError("runtime-manifest.json 的 plugins 必须是数组")
    required = []
    providers = set()
    modules = {}
    for item in plugins:
        if not isinstance(item, dict):
            raise ExportError("无效的运行时插件声明")
        name, module = item.get("name"), item.get("module")
        if (not isinstance(name, str) or not re.fullmatch("[A-Za-z][A-Za-z0-9_]*", name)
                or not isinstance(module, str) or not module.startswith(f"plugins/{name}/")):
            raise ExportError("无效的运行时插件名称或模块路径")
        if name in modules:
            raise ExportError(f"runtime-manifest.json 插件名称重复: {name}")
        modules[name] = module
        required.append(module)
        if "player" not in item:
            continue
        player = item["player"]
        if not isinstance(player, dict) or not isinstance(player.get("project"), str):
            raise ExportError(f"无效的 Player 声明 {name}")
        files = player.get("required_files", [])
        if not isinstance(files, list):
            raise ExportError(f"无效的 Player 文件清单 {name}")
        required.extend(files)
        if player["project"] == PROJECT_SCHEMA:
            providers.add(name)
    for path in required:
        if (not isinstance(path, str) or "\\" in path or ":" in path or "\0" in path
                or any(part in {"", ".", ".."} for part in path.split("/"))):
            raise ExportError(f"无效的运行时文件路径 {path!r}")
    if not providers:
        raise ExportError(f"Player Runtime 缺少支持 {PROJECT_SCHEMA} 的游戏插件")
    missing = [name for name in (*runtime_required(platform_name), *required) if not (runtime / name).is_file()]
    if missing:
        raise ExportError(
            "Player Runtime 不完整，缺少: " + ", ".join(missing) +
            "\n请先构建 package-player 并解压运行时 ZIP。")
    _validate_startup_plugins(runtime, modules, providers, platform_name, "plugins" not in manifest)


def _slug(value: str, fallback: str = "game") -> str:
    cleaned = re.sub(r"[^A-Za-z0-9._-]+", "_", str(value or "")).strip("._-")
    return cleaned or fallback


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def _replace_with_retry(source: Path, target: Path) -> None:
    """Rename a finished staging path, tolerating transient Windows file locks."""
    # Large Player trees can remain locked for more than ten seconds after copying.
    attempts = 20 if source.is_dir() else 6
    for attempt in range(attempts):
        try:
            os.replace(source, target)
            return
        except PermissionError as error:
            if target.exists():
                raise ExportError(f"输出位置已存在，请先移走或换一个 --out: {target}") from error
            if attempt + 1 == attempts:
                raise ExportError(f"无法写入输出位置 {target}: {error}") from error
            time.sleep(min(1.5, 0.2 * (attempt + 1)))


def _project_scripts() -> Path:
    # The installed editor places player_export.py beside the scripts. Source
    # checkouts use trusted local manifests, never code from the target runtime.
    if (_TOOLS_DIR / "legacy-player.json").is_file():
        return _TOOLS_DIR
    for manifest in sorted((ROOT / "plugins").glob("*/plugin.json")):
        data = _read_json(manifest)
        player = data.get("player")
        if not isinstance(player, dict) or player.get("project") != PROJECT_SCHEMA:
            continue
        if "export_scripts" not in data:
            continue
        relative = data["export_scripts"]
        if (not isinstance(relative, str) or "\\" in relative or ":" in relative or "\0" in relative
                or any(part in {"", ".", ".."} for part in relative.split("/"))):
            raise ExportError(f"Invalid export_scripts in {manifest}")
        directory = manifest.parent / relative
        if not directory.is_dir():
            raise ExportError(f"Missing export scripts: {directory}")
        return directory
    raise ExportError(f"No local export scripts for {PROJECT_SCHEMA}")


def _ensure_embedded_python() -> None:
    value = str(_project_scripts())
    if value not in sys.path:
        sys.path.insert(0, value)


def validate_runtime(runtime: Path) -> dict:
    """Validate a clean Player Runtime directory and return its manifest."""
    runtime = runtime.resolve()
    if not runtime.is_dir():
        raise ExportError(f"Player Runtime 目录不存在: {runtime}")
    expected_platform = host_platform()
    manifest_path = runtime / "runtime-manifest.json"
    if not manifest_path.is_file():
        missing = [name for name in runtime_required(expected_platform)
                   if not (runtime / name).exists()]
        raise ExportError(
            "Player Runtime 不完整，缺少: " + ", ".join(missing) +
            "\n请先构建 package-player 并解压运行时 ZIP。")
    manifest = _read_json(manifest_path)
    if manifest.get("schema") != RUNTIME_SCHEMA:
        raise ExportError("runtime-manifest.json 的 schema 不受支持")
    if manifest.get("product") != RUNTIME_PRODUCT:
        raise ExportError("该产物不是 CoronaEngine Player Runtime")
    if not isinstance(manifest.get("version"), str) or not manifest["version"]:
        raise ExportError("runtime-manifest.json 缺少版本号")
    if manifest.get("platform") != expected_platform:
        raise ExportError(
            f"不支持的运行时平台: {manifest.get('platform')!r}"
            f"（当前主机为 {expected_platform!r}）")
    _validate_plugin_payload(runtime, manifest, expected_platform)
    listed = manifest.get("files")
    if not isinstance(listed, list):
        raise ExportError("runtime-manifest.json 缺少 files 列表")
    return manifest


def _validate_project(project: Path) -> dict:
    """Parse every scene and the game config, then return export metadata."""
    project = project.resolve()
    if not project.is_dir():
        raise ExportError(f"工程目录不存在: {project}")
    manifest_path = project / "project.json"
    if not manifest_path.is_file():
        raise ExportError(f"不是 CoronaEngine 工程（缺少 project.json）: {project}")
    _ensure_embedded_python()
    try:
        from archive import project_v2
        from archive.errors import ArchiveParseError
        from game.controller import load_game_config
    except ImportError as error:
        raise ExportError(f"无法加载工程校验器: {error}") from error
    try:
        project_manifest = project_v2.load_manifest(project)
        for scene in project_manifest["scenes"]:
            project_v2.load_project_scene(project, project_manifest, scene["id"])
    except ArchiveParseError as error:
        raise ExportError(f"工程校验失败: {error}") from error
    if project_manifest.get("schema") != PROJECT_SCHEMA:
        raise ExportError("project.json 的 schema 不受支持")
    if not isinstance(project_manifest.get("name"), str) or not project_manifest["name"].strip():
        raise ExportError("project.json 缺少游戏名 name")

    game_config = None
    if (project / "game.json").is_file():
        try:
            game_config = load_game_config(project)
        except ValueError as error:
            raise ExportError(f"game.json 校验失败: {error}") from error
        if game_config is None:
            raise ExportError("存在 game.json 但未能解析游戏配置")
    ui_page = project / "ui" / "index.html"
    if (project / "ui").exists() and not ui_page.is_file():
        raise ExportError("工程存在 ui/ 目录，但缺少 ui/index.html")
    return {
        "manifest": project_manifest,
        "game_config": game_config,
        "ui": "game/ui/index.html" if ui_page.is_file() else None,
    }


def _project_payload(project: Path) -> list[tuple[Path, Path]]:
    """Return (source, relative) pairs from the project's export whitelist."""
    project = project.resolve()
    selected: list[tuple[Path, Path]] = []
    for name in PROJECT_FILES:
        path = project / name
        if path.exists():
            if not path.is_file():
                raise ExportError(f"工程文件不是普通文件: {path}")
            selected.append((path, Path(name)))
    for directory in PROJECT_DIRS:
        root = project / directory
        if not root.exists():
            continue
        if not root.is_dir():
            raise ExportError(f"工程导出目录不是目录: {root}")
        for path in sorted(root.rglob("*")):
            if path.is_symlink():
                raise ExportError(f"工程导出内容不能包含符号链接: {path}")
            if not path.is_file():
                continue
            if path.suffix.lower() in {".pyc", ".pyo"}:
                continue
            resolved = path.resolve()
            try:
                relative = resolved.relative_to(project)
            except ValueError as error:
                raise ExportError(f"工程文件逃逸出工程目录: {path}") from error
            selected.append((resolved, relative))
    return selected


def _refresh_generated_ui(destination: Path) -> None:
    """Recompile only a verified generator-owned page in the staged copy."""
    document = destination / "ui/ui.json"
    page = destination / "ui/index.html"
    if not document.is_file() or not page.is_file():
        return
    try:
        model = json.loads(document.read_text(encoding="utf-8"))
    except ValueError:
        return  # A custom UI can own files with these names too.
    if not isinstance(model, dict) or model.get("format") != "corona.ui/1":
        return
    generated = model.pop("generated", None)
    if (not isinstance(generated, dict) or generated.get("file") != page.name
            or generated.get("sha256") != _sha256(page)):
        return

    _ensure_embedded_python()
    from ui import codegen as ui_codegen

    try:
        content = ui_codegen.compile_document(model).encode("utf-8")
    except ui_codegen.DocumentError as error:
        raise ExportError(f"Cannot compile game UI: {error}") from error
    digest = hashlib.sha256(content).hexdigest()
    if digest == generated["sha256"]:
        return
    page.write_bytes(content)
    generated["sha256"] = digest
    model["generated"] = generated
    document.write_bytes((json.dumps(model, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))


def _copy_project(project: Path, destination: Path) -> list[dict]:
    project = project.resolve()
    destination.mkdir(parents=True, exist_ok=False)
    payload = _project_payload(project)
    for source, relative in payload:
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    _refresh_generated_ui(destination)
    files = []
    for _, relative in payload:
        target = destination / relative
        files.append({
            "path": relative.as_posix(),
            "bytes": target.stat().st_size,
            "sha256": _sha256(target),
        })
    files.sort(key=lambda item: item["path"])
    return files


def _prepare_runtime(runtime: Path, temp_parent: Path) -> tuple[Path, tempfile.TemporaryDirectory | None]:
    """Accept an extracted runtime directory or a runtime ZIP."""
    runtime = runtime.resolve()
    if runtime.is_dir():
        return runtime, None
    if runtime.is_file() and runtime.suffix.lower() == ".zip":
        temporary = tempfile.TemporaryDirectory(prefix="corona-runtime-", dir=str(temp_parent))
        target = Path(temporary.name) / "runtime"
        try:
            with zipfile.ZipFile(runtime) as archive:
                names = [name for name in archive.namelist() if not name.endswith("/")]
                top_level = {name.split("/", 1)[0] for name in names}
                prefix = ""
                if "runtime-manifest.json" not in names and len(top_level) == 1:
                    candidate = next(iter(top_level))
                    if f"{candidate}/runtime-manifest.json" in names:
                        prefix = candidate + "/"
                target.mkdir(parents=True)
                for member in archive.infolist():
                    if member.is_dir() or not member.filename.startswith(prefix):
                        continue
                    relative = member.filename[len(prefix):]
                    if not relative:
                        continue
                    destination = (target / relative).resolve()
                    if not destination.is_relative_to(target.resolve()):
                        raise ExportError(f"运行时 ZIP 包含不安全路径: {member.filename}")
                    destination.parent.mkdir(parents=True, exist_ok=True)
                    file_type = (member.external_attr >> 16) & 0o170000
                    permissions = (member.external_attr >> 16) & 0o777
                    if stat.S_ISLNK(file_type):
                        link_target = archive.read(member).decode("utf-8")
                        if not link_target or Path(link_target).is_absolute():
                            raise ExportError(
                                f"运行时 ZIP 包含不支持的符号链接: {member.filename}")
                        resolved_link = (destination.parent / link_target).resolve()
                        if not resolved_link.is_relative_to(target.resolve()):
                            raise ExportError(
                                f"运行时 ZIP 的符号链接逃逸出运行目录: {member.filename}")
                        destination.symlink_to(link_target)
                        continue
                    with archive.open(member) as source, destination.open("wb") as output:
                        shutil.copyfileobj(source, output)
                    if permissions:
                        destination.chmod(permissions)
        except (OSError, zipfile.BadZipFile) as error:
            temporary.cleanup()
            raise ExportError(f"无法解压运行时 ZIP {runtime}: {error}") from error
        except Exception:
            temporary.cleanup()
            raise
        return target, temporary
    raise ExportError(f"Player Runtime 必须是目录或 ZIP: {runtime}")


def _copy_runtime(runtime: Path, destination: Path) -> None:
    shutil.copytree(
        runtime,
        destination,
        dirs_exist_ok=True,
        ignore=shutil.ignore_patterns("README-运行说明.txt"),
    )


def _write_launcher(package: Path, platform_name: str) -> None:
    if platform_name.startswith("windows-"):
        content = (
            "@echo off\r\n"
            "cd /d \"%~dp0\"\r\n"
            "start \"\" \"corona_engine.exe\" --game \"game\"\r\n"
        )
        (package / "启动游戏.cmd").write_bytes(content.encode("utf-8"))
        return
    name = "启动游戏.command" if platform_name.startswith("macos-") else "启动游戏.sh"
    executable = runtime_executable(platform_name)
    content = (
        "#!/usr/bin/env sh\n"
        "set -eu\n"
        "DIR=$(CDPATH= cd -- \"$(dirname -- \"$0\")\" && pwd)\n"
        "cd \"$DIR\"\n"
        f"exec \"$DIR/{executable}\" --game \"$DIR/game\" \"$@\"\n"
    )
    launcher = package / name
    launcher.write_bytes(content.encode("utf-8"))
    launcher.chmod(0o755)


def _write_readme(package: Path, name: str, version: str, platform_name: str) -> None:
    if platform_name.startswith("windows-"):
        content = (
            f"{name} {version}\r\n"
            "\r\n"
            "双击『启动游戏.cmd』启动。\r\n"
            "游戏 UI 位于 game\\ui\\index.html；没有此文件时使用运行时自带的空白游戏壳。\r\n"
            "存档与日志位于用户数据目录中的 CoronaEngine\\Games\\<游戏ID>。\r\n"
            "请保留 game.manifest.json 与 runtime-manifest.json，它们用于识别游戏和运行时版本。\r\n"
        )
        (package / "游戏说明.txt").write_bytes(content.encode("utf-8-sig"))
        return
    launcher = "启动游戏.command" if platform_name.startswith("macos-") else "启动游戏.sh"
    content = (
        f"{name} {version}\n"
        "\n"
        f"在游戏包根目录运行『{launcher}』启动：./{launcher}\n"
        "游戏 UI 位于 game/ui/index.html；没有此文件时使用运行时自带的空白游戏壳。\n"
        "存档与日志位于用户数据目录中的 CoronaEngine/Games/<游戏ID>。\n"
        "请保留 game.manifest.json 与 runtime-manifest.json，它们用于识别游戏和运行时版本。\n"
    )
    (package / "游戏说明.txt").write_text(content, encoding="utf-8", newline="\n")


def _zip_package(package: Path, archive: Path) -> None:
    archive.parent.mkdir(parents=True, exist_ok=True)
    if archive.exists():
        raise ExportError(f"ZIP 已存在，请先移走或换一个 --out: {archive}")
    handle = tempfile.NamedTemporaryFile(
        prefix=archive.name + ".", suffix=".tmp", dir=archive.parent, delete=False)
    temporary = Path(handle.name)
    handle.close()
    try:
        with zipfile.ZipFile(temporary, "w", compression=zipfile.ZIP_DEFLATED) as output:
            for path in sorted(package.rglob("*")):
                relative = path.relative_to(package)
                arcname = (Path(package.name) / relative).as_posix()
                if path.is_dir():
                    output.writestr(arcname + "/", b"")
                elif path.is_file():
                    output.write(path, arcname)
        _replace_with_retry(temporary, archive)
    finally:
        temporary.unlink(missing_ok=True)


def export_game(
    project: Path,
    runtime: Path,
    out: Path,
    *,
    name: str | None = None,
    version: str | None = None,
    make_zip: bool = False,
) -> dict:
    """Export one game package and return a summary dictionary."""
    project = Path(project).resolve()
    runtime = Path(runtime).resolve()
    out = Path(out).resolve()
    platform_name = host_platform()

    project_info = _validate_project(project)
    runtime_temp = None
    staging = None
    archive = out.parent / (out.name + ".zip") if make_zip else None
    try:
        if archive is not None and archive.exists():
            raise ExportError(f"ZIP 已存在，请先移走或换一个 --out: {archive}")
        out.parent.mkdir(parents=True, exist_ok=True)
        runtime_dir, runtime_temp = _prepare_runtime(runtime, out.parent)
        runtime_manifest = validate_runtime(runtime_dir)
        if out.exists():
            raise ExportError(f"输出位置已存在，请先移走或换一个 --out: {out}")

        project_manifest = project_info["manifest"]
        game_name = (name or project_manifest["name"]).strip()
        game_version = (version or "1.0.0").strip()
        game_id = str(project_manifest.get("id") or project.name)
        if not game_name or not game_version:
            raise ExportError("游戏名和版本号不能为空")

        staging = Path(tempfile.mkdtemp(prefix=f".{out.name}.", dir=str(out.parent)))
        _copy_runtime(runtime_dir, staging)
        if not platform_name.startswith("windows-"):
            executable = staging / runtime_executable(platform_name)
            if executable.is_file():
                executable.chmod(executable.stat().st_mode | 0o111)
        project_files = _copy_project(project, staging / "game")
        _write_launcher(staging, platform_name)
        _write_readme(staging, game_name, game_version, platform_name)

        game_manifest = {
            "schema": GAME_SCHEMA,
            "game": {"id": game_id, "name": game_name, "version": game_version},
            "engine": {
                "version": runtime_manifest["version"],
                "revision": runtime_manifest.get("revision", "unknown"),
                "platform": runtime_manifest["platform"],
                "configuration": runtime_manifest.get("configuration", ""),
                "manifest": "runtime-manifest.json",
            },
            "project": {
                "schema": project_manifest["schema"],
                "startup_scene": project_manifest["startup_scene"],
                "entry": "game",
                "files": project_files,
            },
            "ui": project_info["ui"],
        }
        (staging / "game.manifest.json").write_text(
            json.dumps(game_manifest, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8")

        _replace_with_retry(staging, out)
        staging = None
        summary = {
            "output": str(out),
            "name": game_name,
            "version": game_version,
            "engineVersion": runtime_manifest["version"],
            "files": len(project_files),
        }
        if make_zip:
            assert archive is not None
            _zip_package(out, archive)
            summary["archive"] = str(archive)
        return summary
    finally:
        if runtime_temp is not None:
            runtime_temp.cleanup()
        if staging is not None:
            shutil.rmtree(staging, ignore_errors=True)


def create_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--project", required=True, type=Path, help="要导出的工程目录")
    parser.add_argument("--runtime", required=True, type=Path,
                        help="Player Runtime 目录或 package-player 生成的 ZIP")
    parser.add_argument("--out", required=True, type=Path, help="输出游戏包目录（必须不存在）")
    parser.add_argument("--name", help="覆盖游戏显示名（默认读取 project.json）")
    parser.add_argument("--version", default="1.0.0", help="游戏版本号（默认 1.0.0）")
    parser.add_argument("--zip", action="store_true", dest="make_zip",
                        help="同时生成 <out>.zip（包目录位于压缩包根目录）")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = create_parser().parse_args(argv)
    try:
        summary = export_game(
            args.project,
            args.runtime,
            args.out,
            name=args.name,
            version=args.version,
            make_zip=args.make_zip,
        )
    except ExportError as error:
        print(f"[export-game] {error}", file=sys.stderr)
        return 1
    print(f"[export-game] package: {summary['output']}")
    print(f"[export-game] game: {summary['name']} {summary['version']} "
          f"(engine {summary['engineVersion']}, {summary['files']} project files)")
    if "archive" in summary:
        print(f"[export-game] archive: {summary['archive']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
