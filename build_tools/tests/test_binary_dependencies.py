"""Pinned binary SDK tables and cache layout for the non-submodule dependencies."""

from pathlib import Path

from build_tools import binary_dependencies as deps


ROOT = Path(__file__).resolve().parents[2]


def test_asset_tables_cover_the_pinned_platforms():
    assert set(deps.CEF_ASSETS) == {("Windows", "AMD64"), ("Linux", "x86_64"), ("Darwin", "arm64")}
    assert ("Windows", "AMD64") in deps.SLANG_ASSETS
    assert ("Linux", "x86_64") in deps.SLANG_ASSETS
    assert ("Darwin", "arm64") in deps.SLANG_ASSETS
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
