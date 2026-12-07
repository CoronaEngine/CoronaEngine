"""The pin check must fail loudly and early, and never touch the network in tests."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from build_tools import check_pins
from build_tools.source_workspaces import SourceWorkspace


def _workspace(**overrides) -> SourceWorkspace:
    fields = dict(
        key="demo",
        name="Demo",
        directory=Path("Demo"),
        url="https://example.invalid/Demo.git",
        ref="main",
        commit="a" * 40,
    )
    fields.update(overrides)
    return SourceWorkspace(**fields)


class FakeGit:
    def __init__(self, fetch_returncode: int):
        self.fetch_returncode = fetch_returncode
        self.calls: list[tuple] = []

    def __call__(self, *args, cwd=None):
        self.calls.append(args)
        code = 0 if args[0] == "init" else self.fetch_returncode
        return subprocess.CompletedProcess(args, code, "", "fatal: not our ref" if code else "")


def test_a_reachable_pin_is_silent():
    git = FakeGit(fetch_returncode=0)
    assert check_pins.check(_workspace(), git=git) is None
    fetch = next(call for call in git.calls if call[0] == "fetch")
    assert "a" * 40 in fetch, "the check must ask for the pinned commit itself"


def test_an_unreachable_pin_names_the_commit_and_the_way_out():
    git = FakeGit(fetch_returncode=128)
    message = check_pins.check(_workspace(), git=git)
    assert message is not None
    assert "a" * 40 in message
    assert "Push it first" in message
    assert "demo-sync" in message


def test_main_reports_every_workspace(monkeypatch, capsys):
    good, bad = _workspace(key="good"), _workspace(key="bad", name="Bad")
    monkeypatch.setattr(check_pins, "WORKSPACES", (good, bad))
    monkeypatch.setattr(check_pins, "check", lambda workspace: None if workspace.key == "good" else "Bad: nope")

    assert check_pins.main([]) == 1
    captured = capsys.readouterr()
    assert "OK" in captured.out
    assert "Bad: nope" in captured.err
