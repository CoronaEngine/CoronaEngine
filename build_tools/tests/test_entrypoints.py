"""Exercise relocated entry points and build environment helpers."""

import encodings
from pathlib import Path
import platform
import shutil
import subprocess
import sys
from unittest import mock

import pytest

from build_tools import workflow
from build_tools.paths import BUILD_TOOLS_ROOT, REPO_ROOT


def test_cmake_uses_the_selected_python_for_embedding(tmp_path):
    ninja = (shutil.which("ninja", path=str(Path(sys.executable).parent)) or shutil.which("ninja")
             or workflow.cached_ninja(REPO_ROOT, "RelWithDebInfo"))
    if not ninja:
        pytest.skip("requires Ninja")
    (tmp_path / "requirements-build.txt").write_text("", encoding="utf-8")
    (tmp_path / "CMakeLists.txt").write_text(
        'cmake_minimum_required(VERSION 4.0)\n'
        'project(EmbeddingProbe LANGUAGES NONE)\n'
        'set(CORONA_BUILD_TOOLS_DIR "${PROJECT_SOURCE_DIR}")\n'
        'include(corona_python)\n'
        'if(TARGET Python::Python)\n  message(FATAL_ERROR "build tools linked CPython")\nendif()\n'
        f'include("{REPO_ROOT.as_posix()}/plugins/python/embedding.cmake")\n'
        'corona_python_layout(prefix stdlib extensions)\n'
        'file(WRITE "${PROJECT_SOURCE_DIR}/python.txt" "${Python_EXECUTABLE}\\n${Python_VERSION}\\n'
        '${prefix}/${stdlib}\\n${prefix}/${extensions}")\n'
        'file(GENERATE OUTPUT "${PROJECT_SOURCE_DIR}/runtime.txt" CONTENT "$<TARGET_FILE:Python::Python>")\n',
        encoding="utf-8",
    )
    command = ["cmake", "-S", str(tmp_path), "-B", str(tmp_path / "build"),
               "-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={ninja}",
               f"-DCMAKE_MODULE_PATH={BUILD_TOOLS_ROOT.as_posix()}/cmake",
               f"-DCORONA_PYTHON={Path(sys.executable).as_posix()}"]
    if sys.platform == "win32":
        stale_dll = tmp_path / "previous-python.dll"
        stale_dll.touch()
        command.append(f"-D_Python_RUNTIME_LIBRARY_RELEASE:FILEPATH={stale_dll.as_posix()}")
    subprocess.run(command, check=True)
    executable, version, stdlib, extensions = (tmp_path / "python.txt").read_text().splitlines()
    assert Path(executable).parent.parent == tmp_path / ".venv"
    assert version == platform.python_version()
    assert Path(stdlib).samefile(Path(encodings.__file__).parent.parent)
    assert Path(extensions).is_dir()
    if sys.platform == "win32":
        runtime = Path((tmp_path / "runtime.txt").read_text())
        assert runtime.is_file() and runtime.stem == f"python{sys.version_info.major}{sys.version_info.minor}"


@pytest.mark.parametrize("script", ["dev.py", "scripts/editor_copy_and_build.py"])
def test_script_can_start_outside_repository(script, tmp_path):
    result = subprocess.run(
        [sys.executable, str(BUILD_TOOLS_ROOT / script), "--help"],
        cwd=tmp_path, capture_output=True, text=True, timeout=30,
    )
    assert result.returncode == 0, result.stderr
    assert "usage:" in result.stdout


def test_stale_build_directory_is_reported(tmp_path):
    """A directory provisioned on the other platform must not be reused."""
    with mock.patch.object(workflow.platform, "system", return_value="Linux"):
        generators = tmp_path / "build/tests/debug/generators"
        generators.mkdir(parents=True)
        (generators / "build_host.txt").write_text("Windows\n", encoding="utf-8")
        with pytest.raises(RuntimeError, match="provisioned on Windows"):
            workflow.assert_build_dir_matches_host(tmp_path, "Debug", "tests")

    with mock.patch.object(workflow.platform, "system", return_value="Windows"):
        posix_generators = tmp_path / "build/core/debug/generators"
        posix_generators.mkdir(parents=True)
        (posix_generators / "build_host.txt").write_text("Linux\n", encoding="utf-8")
        with pytest.raises(RuntimeError, match="provisioned on Linux/macOS"):
            workflow.assert_build_dir_matches_host(tmp_path, "Debug", "core")
