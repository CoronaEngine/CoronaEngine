"""Exercise relocated entry points and their Conan command boundaries."""

import encodings
from pathlib import Path
import platform
import shutil
import subprocess
import sys
from unittest import mock

import pytest

from build_tools import conan_cache, workflow
from build_tools.paths import BUILD_TOOLS_ROOT, LOCAL_RECIPES, REPO_ROOT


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
        'include(corona_python_layout)\n'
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


@pytest.mark.parametrize("script", ["dev.py", "conan_cache.py", "scripts/editor_copy_and_build.py"])
def test_script_can_start_outside_repository(script, tmp_path):
    result = subprocess.run(
        [sys.executable, str(BUILD_TOOLS_ROOT / script), "--help"],
        cwd=tmp_path, capture_output=True, text=True, timeout=30,
    )
    assert result.returncode == 0, result.stderr
    assert "usage:" in result.stdout


def test_install_uses_relocated_recipe_and_profiles():
    with mock.patch.object(workflow, "export_local_recipes") as export, \
            mock.patch.object(workflow, "ensure_conan_profile", return_value="profile-under-test"), \
            mock.patch.object(workflow, "run_command") as run, \
            mock.patch.object(workflow, "write_cmake_build_environment") as save:
        workflow.conan_install(
            REPO_ROOT, "RelWithDebInfo", target_family="tests",
            options=["&:with_tests=True"], recipes=LOCAL_RECIPES,
            recipe_toggle_env="CORONA_CONAN_EXPORT_LOCAL_RECIPES",
        )
    command = run.call_args.args[0]
    assert Path(command[2]) == BUILD_TOOLS_ROOT / "conanfile.py"
    assert Path(command[2]).is_file()
    for flag in ("-pr:a", "-pr:b"):
        assert command[command.index(flag) + 1] == "profile-under-test"
    assert run.call_args.kwargs["cwd"] == REPO_ROOT
    assert "user.corona:target_family=tests" in command
    assert "&:with_tests=True" in command
    assert all((REPO_ROOT / recipe / "conanfile.py").is_file() for recipe in export.call_args.args[1])
    save.assert_called_once_with(REPO_ROOT, "RelWithDebInfo", "tests")


def test_profile_resolution_matches_host():
    if platform.system() == "Windows":
        expected = BUILD_TOOLS_ROOT / "conan/profiles/windows-msvc-relwithdebinfo"
        assert workflow.ensure_conan_profile(REPO_ROOT, "RelWithDebInfo") == str(expected)
        assert expected.is_file()
        return

    with mock.patch.object(workflow, "run_command") as run:
        name = workflow.ensure_conan_profile(REPO_ROOT, "RelWithDebInfo")
    assert name == workflow.detected_profile_name("RelWithDebInfo")
    assert run.call_args.args[0][:3] == ("conan", "profile", "detect")


def test_posix_install_detects_profile_and_pins_settings():
    """A detected profile does not carry build_type, cppstd or the generator."""
    with mock.patch.object(workflow.platform, "system", return_value="Linux"), \
            mock.patch.object(workflow, "assert_build_dir_matches_host"), \
            mock.patch.object(workflow, "export_local_recipes"), \
            mock.patch.object(workflow, "write_cmake_build_environment"), \
            mock.patch.object(workflow, "run_command") as run:
        workflow.conan_install(
            REPO_ROOT, "RelWithDebInfo", target_family="tests",
            options=["&:with_tests=True"], recipes=LOCAL_RECIPES,
            recipe_toggle_env="CORONA_CONAN_EXPORT_LOCAL_RECIPES",
        )

    detect, install = (call.args[0] for call in run.call_args_list)
    assert detect[:3] == ("conan", "profile", "detect")
    assert "--force" in detect
    assert detect[detect.index("--name") + 1] == "corona-linux-relwithdebinfo"

    assert install[install.index("-pr:a") + 1] == "corona-linux-relwithdebinfo"
    assert install[install.index("-pr:b") + 1] == "corona-linux-relwithdebinfo"
    assert "build_type=RelWithDebInfo" in install
    assert "compiler.cppstd=20" in install
    assert "tools.cmake.cmaketoolchain:generator=Ninja Multi-Config" in install


def test_stale_build_directory_is_reported(tmp_path):
    """A directory provisioned on the other platform must not be reused."""
    with mock.patch.object(workflow.platform, "system", return_value="Linux"):
        generators = tmp_path / "build/conan/tests/debug/generators"
        generators.mkdir(parents=True)
        (generators / "conanbuild.bat").touch()
        with pytest.raises(RuntimeError, match="provisioned on Windows"):
            workflow.assert_build_dir_matches_host(tmp_path, "Debug", "tests")

    with mock.patch.object(workflow.platform, "system", return_value="Windows"):
        posix_generators = tmp_path / "build/conan/core/debug/generators"
        posix_generators.mkdir(parents=True)
        (posix_generators / "conanbuild.sh").touch()
        with pytest.raises(RuntimeError, match="provisioned on Linux/macOS"):
            workflow.assert_build_dir_matches_host(tmp_path, "Debug", "core")


@pytest.mark.parametrize("package", [None, "fmt/12.1.0"])
def test_cache_update_selects_project_recipe_or_package(package):
    argv = ["update"] + ([package] if package else [])
    args = conan_cache.create_parser().parse_args(argv)
    with mock.patch.object(conan_cache, "export_local_recipes"), \
            mock.patch.object(conan_cache, "ensure_ninja") as prepare, \
            mock.patch.object(conan_cache, "ensure_conan_profile", return_value="profile-under-test"), \
            mock.patch.object(conan_cache, "run_command") as run:
        conan_cache.update_cache(args)
    prepare.assert_called_once_with()
    command = run.call_args.args[0]
    if package:
        assert command[2:4] == ["--requires", package]
    else:
        assert Path(command[2]) == BUILD_TOOLS_ROOT / "conanfile.py"
    assert run.call_args.kwargs["cwd"] == REPO_ROOT
