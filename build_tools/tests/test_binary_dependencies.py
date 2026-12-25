"""Pinned binary SDK tables and cache layout for the non-submodule dependencies."""

import os
from pathlib import Path
import stat
import zipfile

from build_tools import binary_dependencies as deps


ROOT = Path(__file__).resolve().parents[2]


def test_asset_tables_cover_the_pinned_platforms():
    assert set(deps.CEF_ASSETS) == {("Windows", "AMD64"), ("Linux", "AMD64"), ("Darwin", "ARM64")}
    assert ("Windows", "AMD64") in deps.SLANG_ASSETS
    assert ("Linux", "AMD64") in deps.SLANG_ASSETS
    assert ("Darwin", "ARM64") in deps.SLANG_ASSETS
    for asset, digest in (*deps.CEF_ASSETS.values(), *deps.SLANG_ASSETS.values()):
        assert asset
        assert len(digest) == 64 and digest == digest.lower()
    assert len(deps.FFMPEG_SHA256) == 64


def test_binary_cache_lives_under_workspace_not_with_horizon_or_editor():
    cache = deps.cache_root(ROOT)
    assert cache == ROOT / ".workspace/cache/dependencies"
    for root in (deps.cef_root(ROOT), deps.slang_root(ROOT), deps.ffmpeg_root(ROOT)):
        assert root.is_relative_to(cache)
        assert not root.is_relative_to(ROOT / "Horizon")
        assert not root.is_relative_to(ROOT / "CoronaEditor")
        assert not root.is_relative_to(ROOT / "third_party")


def test_zip_extraction_restores_executable_bits_on_unix(tmp_path):
    if os.name == "nt":
        return
    archive = tmp_path / "tool.zip"
    with zipfile.ZipFile(archive, "w") as bundle:
        member = zipfile.ZipInfo("tool/bin/slangc")
        member.create_system = 3  # Unix mode bits are meaningful.
        member.external_attr = (stat.S_IFREG | 0o755) << 16
        bundle.writestr(member, b"#!/bin/sh\nexit 0\n")
        data = zipfile.ZipInfo("tool/share/readme.txt")
        data.create_system = 3
        data.external_attr = (stat.S_IFREG | 0o644) << 16
        bundle.writestr(data, b"readme")

    destination = tmp_path / "extracted"
    deps._extract(archive, destination)
    assert (destination / "bin/slangc").stat().st_mode & 0o777 == 0o755
    assert (destination / "share/readme.txt").stat().st_mode & 0o777 == 0o644
