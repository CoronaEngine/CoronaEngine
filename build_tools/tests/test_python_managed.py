"""The provisioned CPython is pinned per platform and never silently guessed.

The build must be able to start on a machine with no Python 3.13, so the download
is part of the build rather than a documented precondition. These tests keep the
asset table honest: one pinned archive per supported target, and an explicit
"unsupported" answer instead of a fallback that would fetch the wrong ABI.
"""

import shutil
import subprocess
import textwrap
from pathlib import Path

import pytest

CMAKE_DIR = Path(__file__).resolve().parent.parent / "cmake"
CMAKE = shutil.which("cmake")

pytestmark = pytest.mark.skipif(CMAKE is None, reason="cmake is not on PATH")

SCRIPT = textwrap.dedent(
    """
    cmake_minimum_required(VERSION 3.20)
    include("${CMAKE_DIR}/corona_python_managed.cmake")
    corona_managed_python_asset("${PLATFORM}" "${ARCH}" asset sha256)
    message(STATUS "asset=${asset}")
    message(STATUS "sha256=${sha256}")
    """
)


def run_asset_query(tmp_path, platform, arch, module_dir=None):
    """Evaluate the asset table for one target and return name and digest."""
    script = tmp_path / "query.cmake"
    script.write_text(SCRIPT, encoding="utf-8")
    completed = subprocess.run(
        [
            CMAKE,
            f"-DCMAKE_DIR={module_dir or CMAKE_DIR}",
            f"-DPLATFORM={platform}",
            f"-DARCH={arch}",
            "-P",
            str(script),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    assert completed.returncode == 0, completed.stderr
    values = {}
    for line in (completed.stdout + completed.stderr).splitlines():
        for key in ("asset", "sha256"):
            if line.strip() == f"-- {key}=":
                values[key] = ""
            elif f"{key}=" in line:
                values[key] = line.split(f"{key}=", 1)[1].strip()
    return values["asset"], values["sha256"]


@pytest.mark.parametrize(
    ("platform", "arch", "expected_platform_tag"),
    [
        ("windows", "x86_64", "x86_64-pc-windows-msvc"),
        ("linux", "x86_64", "x86_64-unknown-linux-gnu"),
        ("macos", "aarch64", "aarch64-apple-darwin"),
        ("macos", "x86_64", "x86_64-apple-darwin"),
    ],
)
def test_every_supported_target_has_a_pinned_archive(tmp_path, platform, arch, expected_platform_tag):
    asset, sha256 = run_asset_query(tmp_path, platform, arch)

    assert asset.startswith("cpython-3.13.18+")
    assert expected_platform_tag in asset
    assert asset.endswith("-install_only.tar.gz")
    # A pin without a digest is a download that cannot be verified.
    assert len(sha256) == 64
    assert all(character in "0123456789abcdef" for character in sha256)


def test_unsupported_targets_report_no_asset(tmp_path):
    asset, sha256 = run_asset_query(tmp_path, "linux", "aarch64")

    assert asset == ""
    assert sha256 == ""


def test_digests_are_distinct_per_target(tmp_path):
    digests = {
        run_asset_query(tmp_path, platform, arch)[1]
        for platform, arch in [
            ("windows", "x86_64"),
            ("linux", "x86_64"),
            ("macos", "aarch64"),
            ("macos", "x86_64"),
        ]
    }

    assert len(digests) == 4
