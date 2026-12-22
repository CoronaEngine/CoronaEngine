"""The engine core and host modules stay on the dependency side of the boundary.

These guards read the tree directly: a moved header or a newly linked archive is
exactly the kind of change that would otherwise only surface in a clean build of
one of the optional host configurations.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

CORE_DIRECTORIES = (
    "src/core",
    "src/kernel",
    "src/ecs",
    "src/resource",
    "src/systems/acoustics",
    "src/systems/common",
    "src/systems/display",
    "src/systems/geometry",
    "src/systems/mechanics",
    "src/systems/network",
    "src/systems/optics",
    "src/sdk",
    "src/services",
    "src/vision",
)
CORE_FORBIDDEN_INCLUDES = (
    "host/ui",
    "host/script",
    "host/scene_bridge",
    "host/editor_bridge",
    "cef/",
    "nanobind",
    "Python.h",
)
SOURCE_SUFFIXES = (".h", ".hpp", ".cpp", ".cc", ".c")
TEXT_SUFFIXES = SOURCE_SUFFIXES + (".cmake", ".py", ".txt")

_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)


def _files(root: Path, suffixes=SOURCE_SUFFIXES):
    for path in sorted(root.rglob("*")):
        if path.is_file() and path.suffix in suffixes:
            yield path


def _includes(path: Path) -> set[str]:
    text = path.read_text(encoding="utf-8-sig", errors="replace")
    return set(_INCLUDE.findall(text))


def _violations(root: Path, tokens: tuple[str, ...]):
    found = []
    for path in _files(root):
        for include in sorted(_includes(path)):
            if any(token in include for token in tokens):
                found.append(f"{path.relative_to(REPO_ROOT).as_posix()}: {include}")
    return found


def _text(path: Path) -> str:
    return path.read_text(encoding="utf-8-sig", errors="replace")


def test_core_sources_do_not_reach_host_modules():
    found = []
    for directory in CORE_DIRECTORIES:
        found.extend(_violations(REPO_ROOT / directory, CORE_FORBIDDEN_INCLUDES))
    assert not found, "core/service sources include optional host modules:\n" + "\n".join(found)


def test_ui_module_does_not_reach_script_or_cef_entry_ownership():
    found = _violations(REPO_ROOT / "src/host/ui", ("host/script",))
    assert not found, "the UI module includes script code:\n" + "\n".join(found)

    cmake = _text(REPO_ROOT / "src/host/ui/CMakeLists.txt")
    for token in (
        "corona_engine_module.cpp",
        "corona::system::script",
        "Python::Python",
        "nanobind-static",
        "corona::python::runtime",
    ):
        assert token not in cmake, f"the UI module still owns {token}"


def test_script_module_does_not_reach_ui_or_cef():
    found = _violations(REPO_ROOT / "src/host/script", ("host/ui", "cef/"))
    assert not found, "the script module includes UI/CEF code:\n" + "\n".join(found)


def test_scene_bridge_is_sdk_only():
    found = _violations(
        REPO_ROOT / "src/host/scene_bridge",
        ("host/ui", "host/script", "host/editor_bridge"),
    )
    assert not found, "the scene bridge includes host UI/script/editor code:\n" + "\n".join(found)

    cmake = _text(REPO_ROOT / "src/host/scene_bridge/CMakeLists.txt")
    for token in ("CoronaEngine", "corona::system::ui", "corona::system::script", "corona::host::editor"):
        assert token not in cmake, f"the scene bridge links {token}"


def test_display_does_not_include_ui_headers():
    found = _violations(REPO_ROOT / "src/systems/display", ("host/ui",))
    assert not found, "Display includes UI headers:\n" + "\n".join(found)


def test_core_library_does_not_link_optional_host_modules():
    cmake = _text(REPO_ROOT / "src/CMakeLists.txt")
    for token in (
        "corona::system::ui",
        "corona::system::script",
        "nanobind-static",
        "Python::Python",
    ):
        assert token not in cmake, f"CoronaEngine still links {token}"


def test_moved_host_paths_do_not_survive():
    # The guard file itself spells these patterns; every other file must be clean.
    guard = Path(__file__).resolve()
    patterns = (
        r"src/systems/ui",
        r"src/systems/script",
        r"src/sdk_bridge",
        r"src/engine\.(?:cpp|h)",
        r"src/(?:scene_runtime|runtime_support|shared_data_hub|startup_config|game_launch)\.",
        r"src/main\.cpp",
        r"Corona::Editor::SignalMailbox",
        r"Corona::Systems::UI::Dynamic",
    )
    compiled = [re.compile(pattern) for pattern in patterns]
    found = []
    for directory in ("src", "tests", "build_tools", "tools"):
        root = REPO_ROOT / directory
        if not root.exists():
            continue
        for path in _files(root, TEXT_SUFFIXES):
            if path.resolve() == guard:
                continue
            for line_number, line in enumerate(
                path.read_text(encoding="utf-8-sig", errors="replace").splitlines(), start=1
            ):
                if any(pattern.search(line) for pattern in compiled):
                    found.append(f"{path.relative_to(REPO_ROOT).as_posix()}:{line_number}: {line.strip()}")
    assert not found, "stale host paths remain:\n" + "\n".join(found)
