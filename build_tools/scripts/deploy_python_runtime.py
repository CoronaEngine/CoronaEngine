"""Deploy the Python runtime incrementally.

The old POST_BUILD step ran `cmake -E copy_directory_if_different` over the whole conda
`Lib` (about 2 GB and 53k files). CMake compares file contents, so every build re-read both
trees even when nothing changed, which often cost more than compiling the engine.

This script keeps a manifest of (relative path, size, mtime) for the managed roots and only
touches files that actually differ:

- unchanged tree: a quick manifest compare plus one stat per deployed file (no reads), then
  it reports "up to date" and exits;
- changed tree: copies only new/changed files and removes files that disappeared from the
  source, so the runtime mirrors the environment without a full recopy.

CPython's on-disk layout is platform-specific, so the caller names every source tree and the
relative path it deploys to. Windows keeps the standard library in Lib/ and the extension
modules in DLLs/; POSIX keeps both under lib/pythonX.Y/ (extension modules in lib-dynload/):

    python deploy_python_runtime.py \
        --root <env>/Lib Lib --root <env>/DLLs DLLs \
        --destination <runtime>/python-runtime

    python deploy_python_runtime.py \
        --root <env>/lib/python3.13 lib/python3.13 \
        --destination <runtime>/python-runtime
"""

from __future__ import annotations

import argparse
import email.parser
import json
import os
import re
from importlib import metadata
from pathlib import Path
import shutil
import sys
import sysconfig
import tempfile

MANIFEST_NAME = ".deploy-manifest.json"


def _normalize(name: str) -> str:
    """PEP 503 normalization: numpy, NumPy, numpy.libs and numpy-2.0.dist-info agree."""
    return re.sub(r"[-_.]+", "-", name.strip().lower())


def _package_name(head: str) -> str:
    """Normalize a site-packages entry to its distribution name."""
    name = head.lower()
    if name.endswith(".dist-info"):
        # "numpy-2.1.0.dist-info": strip the metadata suffix, then the version.
        name = name[: -len(".dist-info")].rsplit("-", 1)[0]
    elif name.endswith(".libs"):
        name = name[: -len(".libs")]
    else:
        for suffix in (".pyd", ".so", ".dylib", ".dll", ".pth", ".py"):
            if name.endswith(suffix):
                # "typing_extensions.py" -> typing_extensions,
                # "_cffi_backend.cp313-win_amd64.pyd" -> _cffi_backend,
                # "pywin32.pth" -> pywin32
                name = name[: -len(suffix)].split(".", 1)[0]
                break
    return _normalize(name)


def read_requirements(path: Path) -> set[str]:
    """Top-level distributions the deployed runtime is allowed to contain."""
    names: set[str] = set()
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.split("#", 1)[0].strip()
        if not line or line.startswith("-"):
            continue
        match = re.match(r"[A-Za-z0-9][A-Za-z0-9._-]*", line)
        if match:
            names.add(_normalize(match.group(0)))
    return names


def expand(requirements: set[str]) -> set[str]:
    """Add the import package names a distribution provides (Pillow -> PIL)."""
    names = set(requirements)
    for name in requirements:
        try:
            distribution = metadata.distribution(name)
        except metadata.PackageNotFoundError:
            continue
        top_level = distribution.read_text("top_level.txt")
        if top_level:
            names.update(_normalize(line) for line in top_level.splitlines() if line.strip())
            continue
        for file in distribution.files or []:
            parts = file.parts
            if len(parts) > 1 and not parts[0].endswith((".dist-info", ".libs")):
                head = parts[0]
                names.add(_normalize(head[:-3] if head.endswith(".py") else head))
    return names


def dependency_closure(requirements: set[str],
                       extra_requires: dict[str, list[str]] | None = None) -> set[str]:
    """Every installed distribution reachable from ``requirements``, extras and markers included.

    ``allowed()`` only keeps distributions whose name is in this set, so a runtime that ships
    ``fastmcp`` must also ship ``fastmcp-slim[client,server]`` and everything those extras pull in.

    Dependency edges come from the running interpreter *and* from ``extra_requires`` (the deploy
    roots' own ``.dist-info`` metadata): the runtime is copied from the roots and may hold a
    different version than the interpreter runs, so neither side alone is authoritative.
    Markers are evaluated per requested extra; an environment that does not apply (a future
    Python, an unused extra) is skipped instead of failing the deploy.
    """
    try:
        from packaging.requirements import Requirement
        from packaging.utils import canonicalize_name
    except ImportError:
        return set(requirements)

    requires: dict[str, list[str]] = {}
    for distribution in metadata.distributions():
        name = distribution.metadata.get("Name")
        if name:
            requires.setdefault(_normalize(name), []).extend(distribution.requires or [])
    for name, edges in (extra_requires or {}).items():
        requires.setdefault(name, []).extend(edges)

    resolved: set[tuple[str, frozenset[str]]] = set()
    queue: list[tuple[str, frozenset[str]]] = [(name, frozenset()) for name in requirements]
    while queue:
        name, extras = queue.pop()
        if (name, extras) in resolved:
            continue
        resolved.add((name, extras))
        for raw in requires.get(name, []):
            try:
                requirement = Requirement(raw)
            except Exception:
                continue
            if requirement.marker is not None:
                contexts = [{"extra": extra} for extra in (extras or {""})]
                if not any(requirement.marker.evaluate(context) for context in contexts):
                    continue
            queue.append((canonicalize_name(requirement.name),
                          frozenset(canonicalize_name(extra) for extra in requirement.extras)))
    return {name for name, _extras in resolved}


def runtime_roots(roots: list[tuple[Path, str]]) -> list[tuple[Path, str]]:
    """Use the validated virtual environment for the embedded runtime's packages.

    The standard library comes from the base interpreter. Its own site-packages
    can be unrelated to the environment running the build (e.g. no websockets).
    Leave explicit package roots and deployments of other interpreters alone.
    """
    if sys.prefix == sys.base_prefix:
        return roots
    stdlib = Path(sysconfig.get_path("stdlib")).resolve()
    packages = Path(sysconfig.get_path("purelib"))
    destinations = {name for _, name in roots}
    for source, name in roots:
        nested = f"{name}/site-packages"
        if source.resolve() == stdlib and nested not in destinations and packages.is_dir():
            return [*roots, (packages, nested)]
    return roots


def root_metadata(roots: list[tuple[Path, str]]
                  ) -> tuple[dict[str, list[str]], dict[str, set[str]]]:
    """Dependencies and top-level entries declared by the deploy roots' own site-packages.

    Returns ``(requires, heads)`` where ``requires`` maps a normalized distribution name to its
    raw ``Requires-Dist`` lines and ``heads`` maps it to the top-level entries its ``RECORD``
    lists (``win32``, ``pywin32_system32``, ``pywintypes313.dll``, ...). The caller only uses the
    entries for distributions that ended up in the closure.
    """
    requires: dict[str, list[str]] = {}
    heads: dict[str, set[str]] = {}
    destinations = {name for _, name in roots}
    for source, destination in roots:
        if f"{destination}/site-packages" in destinations:
            continue
        site_packages = source if destination.endswith("/site-packages") else source / "site-packages"
        if not site_packages.is_dir():
            continue
        for dist_info in site_packages.glob("*.dist-info"):
            metadata_path = dist_info / "METADATA"
            if not metadata_path.is_file():
                continue
            try:
                text = metadata_path.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            message = email.parser.Parser().parsestr(text)
            name = message.get("Name")
            if not name:
                continue
            key = _normalize(name)
            requires.setdefault(key, []).extend(message.get_all("Requires-Dist") or [])
            record = dist_info / "RECORD"
            if record.is_file():
                try:
                    lines = record.read_text(encoding="utf-8", errors="replace").splitlines()
                except OSError:
                    lines = []
                for line in lines:
                    entry = line.split(",", 1)[0].strip().strip('"')
                    if entry:
                        heads.setdefault(key, set()).add(entry.split("/", 1)[0].lower())
            for name_file in ("top_level.txt", "RECORD"):
                file = dist_info / name_file
                if name_file == "top_level.txt" and file.is_file():
                    try:
                        heads.setdefault(key, set()).update(
                            line.strip().lower()
                            for line in file.read_text(encoding="utf-8").splitlines()
                            if line.strip())
                    except OSError:
                        pass
    return requires, heads


def allowed(relative: str, requirements: set[str] | None) -> bool:
    """With a requirements list, site-packages is limited to those distributions.

    site-packages sits directly below the deployed root on both platforms
    (Lib/site-packages, lib/pythonX.Y/site-packages), so the rule is the same.
    """
    if requirements is None:
        return True
    prefix = "site-packages/"
    if not relative.startswith(prefix):
        return True
    head = relative[len(prefix):].split("/", 1)[0]
    return _package_name(head) in requirements


def normalize_root(relative: str) -> str:
    """Manifest keys always use forward slashes and no leading/trailing separator."""
    value = relative.replace("\\", "/").strip()
    while value.startswith("./"):
        value = value[2:]
    value = value.strip("/")
    if not value or value.startswith("../") or "/../" in value:
        raise ValueError(f"invalid deployment root: {relative!r}")
    return value


def scan(root: Path) -> dict[str, tuple[int, int]]:
    """Walk a tree with os.scandir; Windows fills DirEntry.stat() from the directory read."""
    entries: dict[str, tuple[int, int]] = {}
    stack = [str(root)]
    while stack:
        directory = stack.pop()
        try:
            with os.scandir(directory) as iterator:
                for entry in iterator:
                    if entry.is_dir(follow_symlinks=False):
                        stack.append(entry.path)
                    elif entry.is_file(follow_symlinks=False):
                        stat = entry.stat(follow_symlinks=False)
                        relative = os.path.relpath(entry.path, root).replace(os.sep, "/")
                        entries[relative] = (stat.st_size, stat.st_mtime_ns)
        except OSError:
            continue
    return entries


def collect(roots: list[tuple[Path, str]],
            requirements: set[str] | None = None) -> dict[str, list]:
    """Map "<root>/<relative path>" -> [size, mtime_ns] for every managed file."""
    entries: dict[str, list] = {}
    destinations = {name for _, name in roots}
    for source, destination in roots:
        nested = f"{destination}/site-packages" in destinations
        packages = destination.endswith("/site-packages")
        for relative, (size, mtime) in scan(source).items():
            if nested and relative.startswith("site-packages/"):
                continue
            if not allowed(f"site-packages/{relative}" if packages else relative, requirements):
                continue
            entries[f"{destination}/{relative}"] = [size, mtime]
    return entries


def load_manifest(path: Path) -> dict[str, list] | None:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return data if isinstance(data, dict) else None


def prune_empty_dirs(root: Path) -> None:
    """Removing files leaves their directories behind; drop the empty shells."""
    for directory in sorted((path for path in root.rglob("*") if path.is_dir()),
                            key=lambda path: len(path.parts), reverse=True):
        try:
            if not any(directory.iterdir()):
                directory.rmdir()
        except OSError:
            continue


def write_manifest(path: Path, entries: dict[str, list]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    handle, temporary = tempfile.mkstemp(prefix=".deploy-", dir=path.parent)
    try:
        with os.fdopen(handle, "w", encoding="utf-8") as stream:
            json.dump(entries, stream, ensure_ascii=False, indent=0, sort_keys=True)
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def deployed_matches(destination: Path, entries: dict[str, list],
                     roots: list[tuple[Path, str]]) -> bool:
    deployed: dict[str, tuple[int, int]] = {}
    for _source, root_name in roots:
        for relative, (size, mtime) in scan(destination / root_name).items():
            deployed[f"{root_name}/{relative}"] = (size, mtime)
    return {relative: (size, mtime) for relative, (size, mtime) in entries.items()} == deployed


def deploy(roots: list[tuple[Path, str]], destination: Path,
           requirements: set[str] | None = None) -> int:
    manifest_path = destination / MANIFEST_NAME
    entries = collect(roots, requirements)
    previous = load_manifest(manifest_path)
    sources = {root_name: source for source, root_name in roots}

    if previous == entries and deployed_matches(destination, entries, roots):
        print(f"[python-runtime] up to date ({len(entries)} files)")
        return 0

    copied = 0
    deployed: dict[str, tuple[int, int]] = {}
    for _source, root_name in roots:
        for relative, stat in scan(destination / root_name).items():
            deployed[f"{root_name}/{relative}"] = stat
    for relative, (size, mtime) in entries.items():
        if deployed.get(relative) == (size, mtime):
            continue
        # Roots may nest (a destination can be a prefix of another), so match the
        # longest destination that owns this key.
        owner = max((name for name in sources if relative.startswith(name + "/")),
                    key=len, default=None)
        if owner is None:
            raise RuntimeError(f"no root owns deployment key {relative!r}")
        source = sources[owner] / relative[len(owner) + 1:]
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
        copied += 1

    removed = 0
    if previous is not None:
        for relative in set(previous) - set(entries):
            target = destination / relative
            if target.is_file():
                target.unlink()
                removed += 1
    if removed:
        for _source, root_name in roots:
            prune_empty_dirs(destination / root_name)

    write_manifest(manifest_path, entries)
    print(f"[python-runtime] deployed {copied} changed file(s), removed {removed} stale file(s), "
          f"{len(entries)} managed")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", nargs=2, action="append", required=True,
                        metavar=("SOURCE", "DEST"),
                        help="source directory and the relative path it deploys to; repeatable")
    parser.add_argument("--destination", type=Path, required=True)
    parser.add_argument("--requirements", type=Path,
                        help="only deploy site-packages distributions listed in this file")
    args = parser.parse_args()

    roots: list[tuple[Path, str]] = []
    for source_text, destination_text in args.root:
        source = Path(source_text)
        if not source.is_dir():
            print(f"[python-runtime] missing source directory: {source}", file=sys.stderr)
            return 2
        try:
            roots.append((source, normalize_root(destination_text)))
        except ValueError as error:
            print(f"[python-runtime] {error}", file=sys.stderr)
            return 2
    if len({name for _source, name in roots}) != len(roots):
        print("[python-runtime] duplicate --root destination", file=sys.stderr)
        return 2

    if args.requirements:
        roots = runtime_roots(roots)
        root_requires, root_heads = root_metadata(roots)
        closure = dependency_closure(read_requirements(args.requirements), root_requires)
        requirements = expand(closure)
        for name in closure:
            requirements |= {_package_name(head) for head in root_heads.get(name, ())}
    else:
        requirements = None
    args.destination.mkdir(parents=True, exist_ok=True)
    return deploy(roots, args.destination, requirements)


if __name__ == "__main__":
    raise SystemExit(main())
