"""Ninja discovery, PyPI installation and the commands that need it first."""

from contextlib import contextmanager
import os
from pathlib import Path
import subprocess
from unittest import mock

import pytest

from build_tools import dev, ninja_tool, workflow


@pytest.fixture
def environment(tmp_path, monkeypatch):
    """A project environment that contains no Ninja."""
    prefix = tmp_path / "venv"
    (prefix / "bin").mkdir(parents=True)
    monkeypatch.setattr(ninja_tool.sys, "prefix", str(prefix))
    monkeypatch.setattr(ninja_tool.shutil, "which", lambda name: None)
    monkeypatch.setenv("PATH", str(tmp_path / "no-ninja"))
    return prefix


def environment_ninja(prefix):
    executable = prefix / ("Scripts/ninja.exe" if os.name == "nt" else "bin/ninja")
    executable.parent.mkdir(parents=True, exist_ok=True)
    executable.touch()
    return executable


def ninja_version(command, **kwargs):
    return subprocess.CompletedProcess(command, 0, "1.13.2\n")


@pytest.mark.parametrize("source", ["path", "cache", "environment"])
def test_reuses_existing_ninja_without_installing(environment, monkeypatch, tmp_path, source):
    executable = environment_ninja(environment if source == "environment" else tmp_path / "external")
    if source == "path":
        monkeypatch.setattr(ninja_tool.shutil, "which", lambda name: str(executable))
    with mock.patch.object(ninja_tool.subprocess, "run", side_effect=ninja_version) as run:
        assert ninja_tool.ensure_ninja(str(executable) if source == "cache" else None) == executable
    assert run.call_count == 1
    assert run.call_args.args[0] == [str(executable), "--version"]
    if source != "path":
        assert os.environ["PATH"].split(os.pathsep)[0] == str(executable.parent)


def test_installs_ninja_from_pypi_into_the_environment(environment):
    installs = []

    def run(command, **kwargs):
        if command[:2] == [ninja_tool.sys.executable, "-m"]:
            installs.append(command)
            environment_ninja(environment)
            return subprocess.CompletedProcess(command, 0)
        return ninja_version(command, **kwargs)

    with mock.patch.object(ninja_tool.subprocess, "run", side_effect=run):
        executable = ninja_tool.ensure_ninja(str(environment / "missing-cached-ninja"))

    assert len(installs) == 1
    command = installs[0]
    assert command[1:4] == ["-m", "pip", "install"]
    assert any(requirement.startswith("ninja") for requirement in command)
    assert executable == environment_ninja(environment)
    assert os.environ["PATH"].split(os.pathsep)[0] == str(executable.parent)


def test_installation_failure_stops_the_workflow(environment):
    def run(command, **kwargs):
        if command[:2] == [ninja_tool.sys.executable, "-m"]:
            raise subprocess.CalledProcessError(9, command)
        raise subprocess.CalledProcessError(1, command)

    with mock.patch.object(ninja_tool.subprocess, "run", side_effect=run):
        with pytest.raises(RuntimeError, match="Installing Ninja into .* failed"):
            ninja_tool.ensure_ninja()


def test_successful_pip_exit_still_requires_a_working_ninja(environment):
    with mock.patch.object(
        ninja_tool.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)
    ):
        with pytest.raises(RuntimeError, match="Ninja is not usable"):
            ninja_tool.ensure_ninja()


@pytest.mark.parametrize("outcome", ["1.13.2\n", "1.13.2.git\n", "", "cmake version 4.0.3\n", "1.2\nnoise"])
def test_version_probe_rejects_non_ninja_output(outcome):
    with mock.patch.object(ninja_tool.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, outcome)):
        assert ninja_tool.probe_ninja("ninja") == outcome.startswith("1.13.2")


@pytest.mark.parametrize("error", [OSError("broken"), subprocess.TimeoutExpired("ninja", 30)])
def test_unrunnable_ninja_is_rejected(error):
    with mock.patch.object(ninja_tool.subprocess, "run", side_effect=error):
        assert not ninja_tool.probe_ninja("ninja")


def test_rechecks_after_waiting_for_another_installer(environment, monkeypatch):
    @contextmanager
    def another_installer(_lock_path):
        environment_ninja(Path(ninja_tool.sys.prefix))
        yield

    monkeypatch.setattr(ninja_tool, "file_lock", another_installer)
    with mock.patch.object(ninja_tool.subprocess, "run", side_effect=ninja_version) as run:
        ninja_tool.ensure_ninja()
    assert run.call_count == 1
    assert run.call_args.args[0][-1] == "--version"


@pytest.mark.parametrize("command", ["install", "_bootstrap", "configure", "build", "build-fast", "rebuild", "update"])
def test_build_commands_prepare_ninja_before_work(command):
    with mock.patch.object(dev, "ensure_git"), \
            mock.patch.object(dev, "ensure_tools_on_path"), \
            mock.patch.object(dev, "ensure_ninja", side_effect=RuntimeError("Ninja preparation stopped")) as prepare, \
            mock.patch.object(dev, "install") as install, \
            mock.patch.object(dev, "cmake_build") as build, \
            mock.patch.object(dev, "ensure_workspaces") as workspaces, \
            mock.patch.object(dev, "safe_remove") as remove:
        with pytest.raises(RuntimeError, match="Ninja preparation stopped"):
            dev.execute(dev.create_parser().parse_args([command]))
    prepare.assert_called_once()
    for operation in (install, build, workspaces, remove):
        operation.assert_not_called()


@pytest.mark.parametrize("command", ["status", "horizon-sync", "editor-sync", "clean"])
def test_other_commands_do_not_prepare_ninja(command):
    with mock.patch.object(dev, "ensure_git"), \
            mock.patch.object(dev, "ensure_tools_on_path"), \
            mock.patch.object(dev, "ensure_ninja") as prepare, \
            mock.patch.object(dev, "run_command"), mock.patch.object(dev, "inspect_workspace"), \
            mock.patch.object(dev, "remote_version_advice", return_value=()), \
            mock.patch.object(dev, "sync_workspace"), mock.patch.object(dev, "clean_repo"):
        dev.execute(dev.create_parser().parse_args([command]))
    prepare.assert_not_called()


@pytest.mark.parametrize("working", [False, True])
def test_build_repairs_stale_cache_before_starting_ninja(tmp_path, working):
    directory = workflow.build_dir(tmp_path, "RelWithDebInfo")
    directory.mkdir(parents=True)
    (directory / "CMakeCache.txt").write_text(
        "CMAKE_GENERATOR:INTERNAL=Ninja Multi-Config\nCMAKE_MAKE_PROGRAM:FILEPATH=cached-ninja\n"
    )
    calls = mock.Mock()
    with mock.patch.object(workflow, "probe_ninja", return_value=working), \
            mock.patch.object(workflow, "write_cmake_build_environment", calls.save), \
            mock.patch.object(workflow, "cmake_configure", calls.configure), \
            mock.patch.object(workflow, "load_conan_build_environment", return_value={}), \
            mock.patch.object(workflow, "run_command", calls.build):
        workflow.cmake_build(tmp_path, "RelWithDebInfo", "test-target")
    assert [call[0] for call in calls.mock_calls] == (["build"] if working else ["save", "configure", "build"])
    assert workflow.cached_ninja(tmp_path, "RelWithDebInfo") == "cached-ninja"


def test_other_generators_are_not_treated_as_ninja(tmp_path):
    directory = workflow.build_dir(tmp_path, "Debug")
    directory.mkdir(parents=True)
    (directory / "CMakeCache.txt").write_text("CMAKE_GENERATOR:INTERNAL=Visual Studio 18 2026\n")
    assert workflow.cached_ninja(tmp_path, "Debug") is None
    with mock.patch.object(workflow, "cmake_configure") as configure:
        workflow.repair_ninja_cache(tmp_path, "Debug", "examples")
    configure.assert_not_called()
