"""Provision the editor's pinned Node.js toolchain into the workspace cache.

The build used to get Node.js from Conda. It now downloads the official Node
distribution for the host platform, verifies the SHA-256 that nodejs.org publishes
in SHASUMS256.txt, and unpacks it under ``.workspace/cache/tools`` so every preset
and every CMake configure reuses one copy without network access.

Stdout is reserved for the JSON result consumed by CMake; progress goes to stderr.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from build_tools.file_lock import file_lock

NODE_VERSION = "22.19.0"
DIST_BASE = f"https://nodejs.org/dist/v{NODE_VERSION}"

# (system, machine) -> (asset suffix, archive kind, sha256 from SHASUMS256.txt)
_DISTRIBUTIONS = {
    ("Windows", "AMD64"): ("win-x64", "zip", "ea3fad0e67a991d8477d8c01344b56e69c676ccb733f065b22436994b1253f86"),
    ("Linux", "x86_64"): ("linux-x64", "tar.xz", "c0649af18e6a24f6fe5535a3e86b341dd49a8e71117c8b68bde973ef834f16f2"),
    ("Darwin", "arm64"): ("darwin-arm64", "tar.gz", "c59006db713c770d6ec63ae16cb3edc11f49ee093b5c415d667bb4f436c6526d"),
    ("Darwin", "x86_64"): ("darwin-x64", "tar.gz", "3cfed4795cd97277559763c5f56e711852d2cc2420bda1cea30c8aa9ac77ce0c"),
}


def log(message: str) -> None:
    print(f"[Node.js] {message}", file=sys.stderr, flush=True)


def distribution() -> tuple[str, str, str, str]:
    """Resolve the official distribution for this host."""
    key = (platform.system(), platform.machine())
    entry = _DISTRIBUTIONS.get(key)
    if entry is None:
        supported = ", ".join(f"{system}/{machine}" for system, machine in sorted(_DISTRIBUTIONS))
        raise RuntimeError(
            f"No pinned Node.js {NODE_VERSION} distribution for {key[0]}/{key[1]}. "
            f"Supported: {supported}."
        )
    suffix, kind, sha256 = entry
    return f"node-v{NODE_VERSION}-{suffix}", kind, sha256, f"{DIST_BASE}/node-v{NODE_VERSION}-{suffix}.{kind}"


def probe_node(directory: Path) -> Path | None:
    """Return the directory holding a usable node/npm pair, or None."""
    if not directory.is_dir():
        return None

    layouts = (
        # Official Windows distribution and a Conda-style environment root.
        (directory, directory, directory / "node_modules" / "npm" / "bin" / "npm-cli.js"),
        # Official POSIX distribution and a Conda-style environment prefix.
        (directory / "bin", directory / "bin", directory / "lib" / "node_modules" / "npm" / "bin" / "npm-cli.js"),
        (directory / "Library" / "bin", directory / "Library" / "bin",
         directory / "node_modules" / "npm" / "bin" / "npm-cli.js"),
    )

    for bin_directory, _, npm_cli in layouts:
        node = bin_directory / ("node.exe" if os.name == "nt" else "node")
        npm = bin_directory / ("npm.cmd" if os.name == "nt" else "npm")
        if not (node.is_file() and npm.is_file() and npm_cli.is_file()):
            continue
        environment = os.environ.copy()
        environment["PATH"] = str(bin_directory) + os.pathsep + environment.get("PATH", "")
        try:
            version = subprocess.run(
                [str(node), "--version"], env=environment, capture_output=True,
                text=True, check=True, timeout=30,
            ).stdout.strip()
            if version != f"v{NODE_VERSION}":
                log(f"Ignoring {node} because it reports {version}, not v{NODE_VERSION}")
                continue
            # Drive npm through this exact Node so a shim cannot pick another one.
            npm_version = subprocess.run(
                [str(node), str(npm_cli), "--version"], env=environment,
                capture_output=True, text=True, check=True, timeout=60,
            ).stdout.strip()
            if npm_version:
                return directory
        except (OSError, subprocess.SubprocessError):
            continue
    return None


def download(archive: str, destination: Path, sha256: str, attempts: int = 3) -> None:
    """Fetch the archive, verifying the published digest.

    A single attempt is not enough: a connection that closes early still produces a
    complete-looking file, and the digest is the only thing that notices. Retrying
    turns that into a slow success instead of a hard failure.
    """
    temporary = destination.with_suffix(destination.suffix + ".download")
    for attempt in range(1, attempts + 1):
        log(f"Downloading {archive} (attempt {attempt}/{attempts})")
        try:
            with urllib.request.urlopen(archive, timeout=300) as response, temporary.open("wb") as stream:
                shutil.copyfileobj(response, stream)
            data = temporary.read_bytes()
        except OSError as error:
            log(f"attempt {attempt} failed: {error}")
            temporary.unlink(missing_ok=True)
            continue

        actual = hashlib.sha256(data).hexdigest()
        if actual == sha256:
            temporary.replace(destination)
            return

        log(f"attempt {attempt} got {len(data):,} bytes with sha256 {actual[:16]}... "
            "which does not match nodejs.org/SHASUMS256.txt")
        temporary.unlink(missing_ok=True)

    raise RuntimeError(
        f"Could not download a verified Node.js {NODE_VERSION} archive after {attempts} attempts.\n"
        f"  {archive}\n"
        f"  expected sha256 {sha256}\n"
        "  Check for an intercepting proxy or a truncated download, then retry."
    )


def extract(archive: Path, kind: str, destination: Path) -> None:
    staging = destination.with_name(destination.name + ".staging")
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir(parents=True)
    try:
        if kind == "zip":
            with zipfile.ZipFile(archive) as bundle:
                bundle.extractall(staging)
        else:
            archive_reader = tarfile
            if sys.version_info < (3, 12) and not hasattr(tarfile, "data_filter"):
                from backports import tarfile as archive_reader
            with archive_reader.open(archive, f"r:{'xz' if kind == 'tar.xz' else 'gz'}") as bundle:
                if sys.version_info >= (3, 12):
                    bundle.extractall(staging, filter="data")
                else:
                    # Some early 3.11 releases expose data_filter without the
                    # matching extractall(filter=...) keyword.
                    bundle.extractall(staging)
        entries = list(staging.iterdir())
        if len(entries) != 1 or not entries[0].is_dir():
            raise RuntimeError(f"Unexpected archive layout in {archive.name}")
        # Move the single top-level directory into place.
        shutil.rmtree(destination, ignore_errors=True)
        entries[0].replace(destination)
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def ensure_nodejs(cache_dir: Path) -> Path:
    cache_dir = cache_dir.resolve()
    install_root = cache_dir / "node" / f"v{NODE_VERSION}"
    directory = probe_node(install_root)
    if directory is not None:
        log(f"Using {NODE_VERSION} from {directory}")
        return directory

    with file_lock(cache_dir / "node.lock"):
        directory = probe_node(install_root)  # another preset may have finished first
        if directory is not None:
            return directory

        _, kind, sha256, url = distribution()
        with tempfile.TemporaryDirectory(prefix="node-download-", dir=cache_dir) as work:
            archive = Path(work) / f"node-v{NODE_VERSION}.{kind}"
            download(url, archive, sha256)
            extract(archive, kind, install_root)

        directory = probe_node(install_root)
        if directory is None:
            raise RuntimeError(
                f"Node.js {NODE_VERSION} was unpacked into {install_root} but node/npm are not usable."
            )
        log(f"Installed {NODE_VERSION} in {directory}")
        return directory


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache-dir", required=True, type=Path,
                        help="Tool cache directory, normally <repo>/.workspace/cache/tools")
    arguments = parser.parse_args(argv)
    try:
        node_dir = ensure_nodejs(arguments.cache_dir)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        log(f"ERROR: {error}")
        return 1
    print(json.dumps({"node_dir": node_dir.as_posix(), "version": NODE_VERSION}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
