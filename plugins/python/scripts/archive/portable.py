"""Portable project transactions and asset-reference validation."""

import hashlib
import json
import os
from pathlib import Path, PurePosixPath, PureWindowsPath
from tempfile import NamedTemporaryFile

from .errors import ArchiveParseError


def atomic_replace(path, content):
    temporary = None
    try:
        with NamedTemporaryFile(dir=path.parent, prefix=".scene-", delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(content)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def asset_layout(root):
    """Return (manifest, store, route_prefix) for the v2 content-addressed store."""
    return root / "assets" / "index.json", root / "assets" / "objects", "assets/objects"


def _route_prefix(route, prefix):
    return (isinstance(route, str) and route.startswith(prefix + "/") and "\\" not in route
            and not PureWindowsPath(route).drive and ".." not in PurePosixPath(route).parts
            and ":" not in route and "\0" not in route)


def validate_assets(root, sections, *, verify_hashes, references=None):
    manifest, store, route_prefix = asset_layout(root)
    def fail(code, message, path=manifest):
        raise ArchiveParseError(code, message, path=str(path))

    def require_route(route):
        if not _route_prefix(route, route_prefix):
            fail("unsafe_route", f"Unsafe asset route: {route}")
        path = (root / route).resolve()
        if not path.is_relative_to(store.resolve()):
            fail("unsafe_route", "Asset resolves outside the project asset store", path)
        return path

    try:
        if not manifest.resolve().is_relative_to(root):
            fail("unsafe_route", "Asset manifest is outside the project")
        if not manifest.exists():
            if store.exists():
                fail("invalid_manifest", "Asset store exists without its index")
            return []
        document = json.loads(manifest.read_bytes())
        if (document.get("format"), document.get("version")) != ("corona_scene_assets", 1):
            fail("invalid_manifest", "Unsupported asset manifest")
        bundles = document["bundles"]
        if not isinstance(bundles, list):
            fail("invalid_manifest", "Expected an array of bundles")
        routes = {f["path"] for b in bundles for f in b["files"]}
        missing = []
        prefix_parts = len(PurePosixPath(route_prefix).parts) + 2
        for bundle in bundles:
            main = bundle["main"]
            require_route(main)
            prefix = PurePosixPath(*PurePosixPath(main).parts[:prefix_parts])
            files = {f["path"]: f for f in bundle["files"]}
            dependencies = bundle["dependencies"]
            if not isinstance(dependencies, list) or main not in files:
                fail("invalid_manifest", "Invalid bundle files or dependencies")
            for route in dependencies:
                require_route(route)
                if route not in routes:
                    fail("missing_dependency", "Unknown bundle dependency", route)
            if files.keys() - {main} - set(dependencies):
                fail("invalid_dependencies", "Unrecorded bundle dependency")
            digest = hashlib.sha256()
            complete = True
            for route, entry in sorted(files.items()):
                path = require_route(route)
                if not PurePosixPath(route).is_relative_to(prefix):
                    fail("unsafe_route", "Asset escapes its bundle", path)
                if not path.is_file():
                    complete = False
                    missing.append(ArchiveParseError("missing_asset", "Manifest asset is missing",
                                                     path=str(path), recoverable=True).to_diagnostic())
                    continue
                if path.stat().st_size != entry["size"]:
                    fail("size_mismatch", "Manifest asset size mismatch", path)
                if verify_hashes:
                    digest.update(PurePosixPath(route).relative_to(prefix).as_posix().encode() + b"\0")
                    asset_hash = hashlib.sha256()
                    with path.open("rb") as stream:
                        while chunk := stream.read(1 << 20):
                            digest.update(chunk)
                            asset_hash.update(chunk)
                    if asset_hash.hexdigest() != entry["sha256"]:
                        fail("hash_mismatch", "Manifest asset hash mismatch", path)
            if verify_hashes and complete and digest.hexdigest() != bundle["sha256"]:
                fail("bundle_hash_mismatch", "Bundle hash mismatch")
        # A route is the only asset reference the format has: the actor's model path.
        for key, value in sections.get("actors", {}).items():
            if not key.endswith(".route") or not value:
                continue
            if not _route_prefix(value, route_prefix) or value not in routes:
                error = ArchiveParseError("untrusted_asset_route", f"Unlisted resource in actors.{key}: {value}",
                                          path=value, details={"field": f"actors.{key}"})
                if references is None:
                    raise error
                missing.append(error.to_diagnostic())
                continue
            if references is not None:
                references.add(value)
        return missing
    except ArchiveParseError:
        raise
    except (AttributeError, KeyError, OSError, TypeError, ValueError) as exc:
        fail("invalid_manifest", str(exc))
