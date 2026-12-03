"""Prepare the environment the build hands to its child processes.

``dev.py`` and ``conan_cache.py`` run under ``.venv``'s interpreter, but nothing
activates that environment: a bare ``conan`` in a command tuple only resolves if
the caller already had it on PATH. Prepending the interpreter's script directory
once, at start-up, keeps every child process (Conan, Ninja, git hooks) consistent
with the interpreter that launched it.

Everything here changes only this process and what it starts. The user's and the
machine's environments are never written, so a checkout behaves the same on every
machine and no global configuration is needed to build.
"""

import os
from pathlib import Path
import sys


# Hosts the build downloads large archives from that the inherited proxy makes
# slower. cef-binary is a 318 MB tar.bz2 served by this host: measured 1.6 MB/s
# directly against 0.4 MB/s through the local proxy, so a first configure spends
# roughly ten extra minutes downloading it. GitHub releases and clones are the
# opposite on the same network and must keep using the proxy, which is why this
# is a per-host bypass rather than "turn the proxy off for the build".
PROXY_BYPASS_HOSTS = ("cef-builds.spotifycdn.com",)


def script_dir() -> Path:
    """Directory holding this interpreter's console scripts (venv Scripts/ or bin/)."""
    # Do not resolve symlinks: a POSIX virtual environment links `bin/python` at
    # the base interpreter, so resolving it returns the base installation's
    # script directory instead of the venv's. That directory holds no `conan`
    # or `ninja`, and every child process then fails to find them.
    return Path(sys.executable).parent


def ensure_tools_on_path() -> Path:
    """Put the interpreter's script directory first on PATH and return it."""
    directory = script_dir()
    entries = [Path(entry).resolve() for entry in os.environ.get("PATH", "").split(os.pathsep) if entry]
    if directory not in entries:
        os.environ["PATH"] = str(directory) + os.pathsep + os.environ.get("PATH", "")
    return directory


def _proxy_entries(value: str) -> list[str]:
    return [entry.strip() for entry in value.split(",") if entry.strip()]


def ensure_proxy_bypass(hosts: tuple[str, ...] = PROXY_BYPASS_HOSTS) -> None:
    """Let ``hosts`` reach the network without the proxy this process inherited.

    Conan's HTTP layer is a plain ``requests`` session with ``trust_env`` on, so
    it reads ``NO_PROXY``/``no_proxy`` from the environment exactly as curl does;
    nothing has to be configured in Conan itself.

    Both spellings are written with the union of what was already there, because
    requests consults the lowercase name first while other tools read the
    uppercase one, and neither may lose the entries it had. On Windows the two
    names address one variable, so this cannot diverge.
    """
    merged: list[str] = []
    known: set[str] = set()
    for name in ("NO_PROXY", "no_proxy"):
        for entry in _proxy_entries(os.environ.get(name, "")):
            key = entry.casefold()
            if key not in known:
                known.add(key)
                merged.append(entry)

    merged.extend(host for host in hosts if host.casefold() not in known)

    os.environ["NO_PROXY"] = ",".join(merged)
    os.environ["no_proxy"] = ",".join(merged)


def locate(name: str) -> str:
    """Absolute path of a tool installed next to the interpreter, else its bare name."""
    suffix = ".exe" if os.name == "nt" else ""
    candidate = script_dir() / f"{name}{suffix}"
    return str(candidate) if candidate.is_file() else name
