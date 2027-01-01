"""Pinned binary SDK tables and cache layout for the non-submodule dependencies."""

import json
import os
from pathlib import Path
import stat
import zipfile

import pytest

from build_tools import binary_dependencies as deps


ROOT = Path(__file__).resolve().parents[2]


def test_asset_tables_cover_the_pinned_platforms():
    sdk = json.loads((ROOT / "plugins/cef/plugin.json").read_text(encoding="utf-8"))["binary_sdk"]
    assert set(sdk["assets"]) == {"Windows-AMD64", "Linux-AMD64", "Darwin-ARM64"}
    for asset in sdk["assets"].values():
        assert asset["name"] and len(bytes.fromhex(asset["sha256"])) == 32
    assert ("Windows", "AMD64") in deps.SLANG_ASSETS
    assert ("Linux", "AMD64") in deps.SLANG_ASSETS
    assert ("Darwin", "ARM64") in deps.SLANG_ASSETS
    for asset, digest in deps.SLANG_ASSETS.values():
        assert asset
        assert len(digest) == 64 and digest == digest.lower()
    assert len(deps.FFMPEG_SHA256) == 64


def test_binary_cache_lives_under_workspace_not_with_horizon_or_editor():
    cache = deps.cache_root(ROOT)
    assert cache == ROOT / ".workspace/cache/dependencies"
    for root in (deps.slang_root(ROOT), deps.ffmpeg_root(ROOT)):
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


def test_plugin_sdk_uses_pinned_download_and_reuses_cache(tmp_path, monkeypatch):
    sdk = json.loads((ROOT / "plugins/cef/plugin.json").read_text(encoding="utf-8"))["binary_sdk"]
    monkeypatch.setattr(deps, "_platform_key", lambda: ("Linux", "AMD64"))
    calls = []
    monkeypatch.setattr(deps, "_download", lambda *args: calls.append(args))

    def extract(archive, dest):
        assert dest == deps.cache_root(tmp_path) / "cef-binary" / sdk["version"] / "linux64"
        dest.mkdir(parents=True)
        (dest / ".ready").touch()

    monkeypatch.setattr(deps, "_extract", extract)
    for _ in range(2):
        deps._prepare_plugin_sdk(tmp_path, "cef", sdk)
    url = sdk["url"].replace("{asset}", "linux64")
    assert calls == [(deps.cache_root(tmp_path) / "downloads" / url.split("/")[-1],
                      url, sdk["assets"]["Linux-AMD64"]["sha256"])]
    for changes in ({"version": ".."}, {"url": "file:///bad.zip"}, {"assets": {}}):
        with pytest.raises(RuntimeError):
            deps._prepare_plugin_sdk(tmp_path, "cef", {**sdk, **changes})
    assert len(calls) == 1
