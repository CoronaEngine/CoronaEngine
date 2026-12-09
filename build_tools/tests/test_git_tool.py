"""Git is a system prerequisite: the build reuses it and never provisions it."""

import os
from pathlib import Path
import subprocess
from unittest import mock

import pytest

from build_tools import dev, git_tool


def git_version(command, **kwargs):
    return subprocess.CompletedProcess(command, 0, "git version 2.50.0\n")


@pytest.fixture
def project_environment(tmp_path, monkeypatch):
    """A project environment that deliberately contains no Git."""
    prefix = tmp_path / "venv"
    (prefix / "bin").mkdir(parents=True)
    monkeypatch.setenv("PATH", str(tmp_path / "empty-path"))
    return prefix


def test_reuses_the_git_found_on_path(monkeypatch, tmp_path):
    executable = tmp_path / "system-git" / "git"
    executable.parent.mkdir(parents=True)
    executable.touch()
    monkeypatch.setattr(git_tool.shutil, "which", lambda name: str(executable))
    with mock.patch.object(git_tool.subprocess, "run", side_effect=git_version) as run:
        assert git_tool.ensure_git() == executable
    assert run.call_count == 1
    assert run.call_args.args[0] == [str(executable), "--version"]


def test_exposes_the_selected_git_to_subprocesses(monkeypatch, tmp_path):
    executable = tmp_path / "system-git" / "git"
    executable.parent.mkdir(parents=True)
    executable.touch()
    monkeypatch.setattr(git_tool.shutil, "which", lambda name: None)
    monkeypatch.setenv("PATH", "existing")
    git_tool._use_git(executable)
    assert os.environ["PATH"].split(os.pathsep)[0] == str(executable.parent)


def test_an_environment_git_can_be_selected_explicitly(project_environment, monkeypatch):
    executable = project_environment / "bin" / "git"
    executable.touch()
    monkeypatch.setattr(git_tool.shutil, "which", lambda name: None)
    with mock.patch.object(git_tool.subprocess, "run", side_effect=git_version):
        assert git_tool.find_git(project_environment) == executable


def test_missing_git_is_reported_with_install_instructions(project_environment, monkeypatch):
    monkeypatch.setattr(git_tool.shutil, "which", lambda name: None)
    with pytest.raises(RuntimeError, match="Git was not found on PATH.*install Git"):
        git_tool.ensure_git()


def test_a_broken_git_binary_is_not_accepted(monkeypatch, tmp_path):
    executable = tmp_path / "git"
    executable.touch()
    monkeypatch.setattr(git_tool.shutil, "which", lambda name: str(executable))
    with mock.patch.object(git_tool.subprocess, "run", side_effect=subprocess.CalledProcessError(1, ["git"])):
        assert git_tool.find_git() is None


@pytest.mark.parametrize("command", [
    "status", "install", "_bootstrap", "configure", "build", "build-fast",
    "rebuild", "update", "horizon-sync", "editor-sync",
])
def test_every_git_command_prepares_git_before_any_work(command):
    with mock.patch.object(dev, "ensure_git", side_effect=RuntimeError("Git preparation stopped")) as prepare, \
            mock.patch.object(dev, "ensure_tools_on_path"), \
            mock.patch.object(dev, "run_command") as run, \
            mock.patch.object(dev, "ensure_workspaces") as workspaces, \
            mock.patch.object(dev, "sync_workspace") as sync, \
            mock.patch.object(dev, "safe_remove") as remove:
        with pytest.raises(RuntimeError, match="Git preparation stopped"):
            dev.execute(dev.create_parser().parse_args([command]))
    prepare.assert_called_once_with()
    for operation in (run, workspaces, sync, remove):
        operation.assert_not_called()


def test_clean_does_not_need_git():
    with mock.patch.object(dev, "ensure_git") as prepare, \
            mock.patch.object(dev, "ensure_tools_on_path"), \
            mock.patch.object(dev, "clean_repo") as clean:
        dev.execute(dev.create_parser().parse_args(["clean"]))
    prepare.assert_not_called()
    clean.assert_called_once_with(dev.REPO_ROOT)
