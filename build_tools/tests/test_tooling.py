"""The build prepares the environment of its children and never the user's."""

import os

import pytest

from build_tools.tooling import ensure_proxy_bypass

HOST = "downloads.example.test"


def reset_proxy_environment(monkeypatch):
    """Start every test from "no bypass list", whatever the developer machine had."""
    monkeypatch.delenv("NO_PROXY", raising=False)
    monkeypatch.delenv("no_proxy", raising=False)


def test_appends_the_bypass_host(monkeypatch):
    reset_proxy_environment(monkeypatch)
    monkeypatch.setenv("NO_PROXY", "localhost,127.0.0.1")

    ensure_proxy_bypass((HOST,))

    # The two names are one variable on Windows and two on POSIX; either way both
    # spellings must carry the host, because requests reads the lowercase one.
    for name in ("NO_PROXY", "no_proxy"):
        assert os.environ[name] == f"localhost,127.0.0.1,{HOST}"


def test_starts_from_an_empty_environment(monkeypatch):
    reset_proxy_environment(monkeypatch)

    ensure_proxy_bypass((HOST,))

    assert os.environ["NO_PROXY"] == HOST


def test_is_idempotent_and_case_insensitive(monkeypatch):
    reset_proxy_environment(monkeypatch)
    monkeypatch.setenv("NO_PROXY", HOST.upper())

    ensure_proxy_bypass((HOST,))
    first = os.environ["NO_PROXY"]
    ensure_proxy_bypass((HOST,))

    assert os.environ["NO_PROXY"] == first
    assert first.casefold().count(HOST) == 1


@pytest.mark.skipif(os.name == "nt", reason="Windows has one case-insensitive variable")
def test_unions_entries_that_only_one_spelling_had(monkeypatch):
    reset_proxy_environment(monkeypatch)
    monkeypatch.setenv("NO_PROXY", "example.test")
    monkeypatch.setenv("no_proxy", ".local")

    ensure_proxy_bypass((HOST,))

    for name in ("NO_PROXY", "no_proxy"):
        entries = os.environ[name].split(",")
        assert "example.test" in entries
        assert ".local" in entries
        assert entries.count(HOST) == 1


def test_touches_no_other_variable(monkeypatch):
    reset_proxy_environment(monkeypatch)
    monkeypatch.setenv("HTTPS_PROXY", "http://127.0.0.1:10809")
    monkeypatch.setenv("CORONA_UNRELATED", "keep-me")
    before = dict(os.environ)

    ensure_proxy_bypass((HOST,))

    after = dict(os.environ)
    changed = {
        key for key in before
        if key not in ("NO_PROXY", "no_proxy") and before[key] != after.get(key)
    }
    assert changed == set()
    assert after["HTTPS_PROXY"] == "http://127.0.0.1:10809"
    assert after["CORONA_UNRELATED"] == "keep-me"
