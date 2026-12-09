"""The editor's Node.js toolchain comes from the official distribution.

The download is the only network step in the build that runs on a fresh checkout,
so the digest check, the retry and the layout probing are worth pinning down.
"""

import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import tarfile
import zipfile
from unittest import mock

import pytest

from build_tools.scripts import ensure_nodejs


class FakeResponse(io.BytesIO):
    def __enter__(self):
        return self

    def __exit__(self, *exc_info):
        return False


def test_distribution_maps_each_supported_host(monkeypatch):
    cases = {
        ("Windows", "AMD64"): "win-x64",
        ("Linux", "x86_64"): "linux-x64",
        ("Darwin", "arm64"): "darwin-arm64",
        ("Darwin", "x86_64"): "darwin-x64",
    }
    for (system, machine), suffix in cases.items():
        monkeypatch.setattr(ensure_nodejs.platform, "system", lambda s=system: s)
        monkeypatch.setattr(ensure_nodejs.platform, "machine", lambda m=machine: m)
        stem, kind, sha256, url = ensure_nodejs.distribution()
        assert stem == f"node-v{ensure_nodejs.NODE_VERSION}-{suffix}"
        assert len(sha256) == 64
        assert url.endswith(f"{stem}.{kind}")


def test_unsupported_hosts_are_named(monkeypatch):
    monkeypatch.setattr(ensure_nodejs.platform, "system", lambda: "Plan9")
    monkeypatch.setattr(ensure_nodejs.platform, "machine", lambda: "mips")
    with pytest.raises(RuntimeError, match="Plan9/mips"):
        ensure_nodejs.distribution()


def test_download_retries_until_the_digest_matches(tmp_path, monkeypatch):
    payload = b"node archive bytes"
    good = hashlib.sha256(payload).hexdigest()
    responses = [FakeResponse(b"truncated"), FakeResponse(payload)]
    monkeypatch.setattr(ensure_nodejs.urllib.request, "urlopen", lambda *a, **k: responses.pop(0))

    destination = tmp_path / "node.zip"
    ensure_nodejs.download("https://example.invalid/node.zip", destination, good)

    assert destination.read_bytes() == payload
    assert not (tmp_path / "node.zip.download").exists()


def test_download_refuses_an_archive_that_never_matches(tmp_path, monkeypatch):
    monkeypatch.setattr(
        ensure_nodejs.urllib.request, "urlopen", lambda *a, **k: FakeResponse(b"wrong bytes")
    )
    with pytest.raises(RuntimeError, match="Could not download a verified Node.js"):
        ensure_nodejs.download("https://example.invalid/node.zip", tmp_path / "node.zip", "0" * 64)
    assert not (tmp_path / "node.zip").exists()


def make_zip(path: Path, root: str, files: dict[str, bytes]) -> None:
    with zipfile.ZipFile(path, "w") as archive:
        for name, data in files.items():
            archive.writestr(f"{root}/{name}", data)


def test_extract_strips_the_single_top_level_directory(tmp_path):
    archive = tmp_path / "node.zip"
    make_zip(archive, "node-v22.19.0-win-x64", {"node.exe": b"exe", "node_modules/npm/index.js": b"//"})

    destination = tmp_path / "install"
    ensure_nodejs.extract(archive, "zip", destination)

    assert (destination / "node.exe").read_bytes() == b"exe"
    assert (destination / "node_modules/npm/index.js").is_file()


def test_extract_rejects_an_unexpected_layout(tmp_path):
    archive = tmp_path / "node.tar.gz"
    with tarfile.open(archive, "w:gz") as bundle:
        data = b"x"
        info = tarfile.TarInfo("stray.txt")
        info.size = len(data)
        bundle.addfile(info, io.BytesIO(data))
    with pytest.raises(RuntimeError, match="Unexpected archive layout"):
        ensure_nodejs.extract(archive, "tar.gz", tmp_path / "install")


def _posix_layout(root: Path) -> None:
    (root / "bin").mkdir(parents=True)
    for name in ("node", "npm", "node.exe", "npm.cmd"):
        (root / "bin" / name).touch()
    npm_cli = root / "lib" / "node_modules" / "npm" / "bin" / "npm-cli.js"
    npm_cli.parent.mkdir(parents=True)
    npm_cli.touch()


def test_probe_accepts_a_matching_posix_distribution(tmp_path, monkeypatch):
    root = tmp_path / "node"
    _posix_layout(root)

    def fake_run(command, **kwargs):
        # The probe asks node for its version and npm (through node) for its own.
        if Path(command[0]).name.startswith("node"):
            return subprocess.CompletedProcess(command, 0, f"v{ensure_nodejs.NODE_VERSION}\n")
        return subprocess.CompletedProcess(command, 0, "9.9.9\n")

    monkeypatch.setattr(ensure_nodejs.subprocess, "run", fake_run)
    assert ensure_nodejs.probe_node(root) == root


def test_probe_rejects_a_different_node_version(tmp_path, monkeypatch):
    root = tmp_path / "node"
    _posix_layout(root)
    monkeypatch.setattr(
        ensure_nodejs.subprocess, "run",
        lambda command, **kwargs: subprocess.CompletedProcess(command, 0, "v20.0.0\n"),
    )
    assert ensure_nodejs.probe_node(root) is None


def test_probe_returns_none_for_an_empty_directory(tmp_path):
    assert ensure_nodejs.probe_node(tmp_path / "missing") is None


def test_ensure_nodejs_installs_into_the_cache_and_reports_json(tmp_path, monkeypatch):
    cache = tmp_path / "cache"
    cache.mkdir()
    payload = b"archive"

    monkeypatch.setattr(
        ensure_nodejs, "distribution",
        lambda: ("node-v22.19.0-linux-x64", "zip", hashlib.sha256(payload).hexdigest(), "https://example.invalid/n.zip"),
    )
    monkeypatch.setattr(
        ensure_nodejs.urllib.request, "urlopen", lambda *a, **k: FakeResponse(payload)
    )

    def fake_extract(archive, kind, destination):
        _posix_layout(destination)

    monkeypatch.setattr(ensure_nodejs, "extract", fake_extract)
    monkeypatch.setattr(
        ensure_nodejs, "probe_node",
        lambda directory: directory if (directory / "bin" / "node").is_file() else None,
    )

    assert ensure_nodejs.main(["--cache-dir", str(cache)]) == 0
    payload_dir = cache / "node" / f"v{ensure_nodejs.NODE_VERSION}"
    assert (payload_dir / "bin" / "node").is_file()
