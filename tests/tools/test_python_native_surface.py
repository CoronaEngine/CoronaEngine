"""Rules about the Python face: what it may reach, and what the module must keep installing.

There are two Python surfaces and no third: the host support entries the embedded runtime calls,
and the process-wide dynamic registry, which the native module re-exports as namespaces
(``CoronaEngine.scene.create``) and the MCP tools reach through ``bridge.call``. The archive layer
is pure Python and never touches either.
"""
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

import python_surface

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
MODULE = ROOT / "src/host/script/python/corona_engine_module.cpp"
LOADER = "embedded_python/host/native.py"
MCP_DIR = ROOT / "embedded_python/mcp_server"
SDK_BRIDGE = ROOT / "src/host/scene_bridge/scene_bridge.cpp"
EDITOR_BRIDGE = ROOT / "src/host/editor_bridge/editor_bridge.cpp"

# A file binds into the module if it declares a module-level `m.def("name"`, a
# `nb::class_<T>(<owner>, "Name")` or a submodule. `NB_MODULE(CoronaEngine, m)` is the only
# module in the tree.
BINDS = re.compile(r'^\s*m\.def\(\s*"\w+"|class_<[^>]*>\(\s*\w+\s*,\s*"\w+"|def_submodule\(',
                   re.M)
SUBMODULE = re.compile(r'(\w+)\s*=\s*m\.def_submodule\(\s*"(\w+)"', re.S)
CLASS = re.compile(r'class_<[^>]*>\(\s*(\w+)\s*,\s*"(\w+)"')
MODULE_FN = re.compile(r'^\s*m\.def\(\s*"(\w+)"')
MEMBER = re.compile(r'^\s*\.def(?:_static|_ro|_rw)?\(')
GROUP_CALL = re.compile(r"::(\w+)\s*\(\s*m\s*\)")

# Doors that would bypass the dynamic registry: the old editor scene-operation layer and its
# request/method types. A Python binding that names one of these is a second contract.
BYPASS_SEMANTICS = (
    "cef_scene_operations.h",
    "editor_scene_access.h",
    "editor_operation_table.h",
    "execute_scene_operation",
    "execute_window_operation",
    "SceneRequest",
    "SceneMethod",
    "SceneReply",
    "WindowRequest",
    "WindowMethod",
)


def _discover_binding_sources() -> list[str]:
    found = []
    for path in sorted(SRC.rglob("*")):
        if path.suffix not in {".cpp", ".h", ".hpp"} or not path.is_file():
            continue
        if BINDS.search(path.read_text(encoding="utf-8-sig", errors="replace")):
            found.append(path.relative_to(ROOT).as_posix())
    return found


def _surface() -> tuple[dict[str, int], list[str], dict[str, str]]:
    """(class -> member count, functions, submodule vars) as the sources declare them."""
    submodule_vars: dict[str, str] = {}
    classes: dict[str, int] = {}
    functions: list[str] = []
    current: str | None = None
    for relative in _discover_binding_sources():
        text = (ROOT / relative).read_text(encoding="utf-8-sig")
        for match in SUBMODULE.finditer(text):
            submodule_vars[match.group(1)] = match.group(2)
        for line in text.splitlines():
            match = CLASS.search(line)
            if match:
                current = match.group(2)
                classes[current] = 0
                continue
            module = MODULE_FN.match(line)
            if module:
                current = None
                functions.append(module.group(1))
                continue
            if MEMBER.match(line) and current is not None:
                classes[current] += 1
    return classes, functions, submodule_vars


def _called_by_python() -> set[str]:
    names = set()
    for path in sorted(MCP_DIR.glob("*.py")):
        text = path.read_text(encoding="utf-8")
        names.update(re.findall(r'call\(\s*"([\w.]+)"', text))
    return names


def _registered_by_sdk_bridge() -> set[str]:
    names = set()
    for path in (SDK_BRIDGE, EDITOR_BRIDGE):
        text = path.read_text(encoding="utf-8-sig")
        # Only explicitly exported functions can be reached through the script ABI.
        for declaration in re.finditer(r'\.function\(\s*"([\w.]+)"([^;]*);', text):
            if ".expose_to_scripts()" in declaration[2]:
                names.add(declaration[1])
    return names


def test_the_binding_is_still_discoverable():
    # A moved or reformatted binding would make the rules below pass over nothing.
    _, functions, _ = _surface()
    assert functions, "no module-level `m.def` found - did the binding change shape?"


def test_the_object_model_is_gone():
    _, _, submodules = _surface()
    assert not submodules, (
        f"a submodule came back: {sorted(submodules.values())}. The object model was deleted "
        "on purpose - deleting it again starts with this guard")


def test_removed_names_are_not_bound_anywhere():
    text = "\n".join(
        (ROOT / relative).read_text(encoding="utf-8-sig")
        for relative in _discover_binding_sources()
    )
    text += "\n" + MODULE.read_text(encoding="utf-8-sig")
    returned = sorted(name for name in python_surface.ABSENT_MODULE_NAMES
                      if re.search(rf'"{re.escape(name)}"|{re.escape(name)}\s*\(', text))
    assert not returned, (
        f"names the deletion removed are back in the module: {returned}")


def test_the_python_face_does_not_bypass_the_dynamic_registry():
    """Python reaches the scene only through registered `scene.*`-style names.

    Naming the old scene-operation layer would be a second contract, and the dynamic registry
    is the only one that has a C++ owner.
    """
    offenders = {}
    for path in sorted((ROOT / "embedded_python").rglob("*.py")):
        text = path.read_text(encoding="utf-8", errors="replace")
        hit = sorted(name for name in BYPASS_SEMANTICS if name in text)
        if hit:
            offenders[path.relative_to(ROOT).as_posix()] = hit
    assert not offenders, (
        f"the Python face names the scene-operation layer: {offenders}. Editor semantics go "
        "through the dynamic registry or they do not go")

    for retired in ("cef_scene_operations.h", "editor_operation_table.h"):
        assert not list(SRC.rglob(retired)), f"{retired} came back"


def test_the_mcp_tools_only_call_registered_dynamic_functions():
    called = _called_by_python()
    registered = _registered_by_sdk_bridge()

    assert called, "the MCP tools call no dynamic function - did the wrappers change shape?"
    assert registered, "src/host/scene_bridge registers no dynamic function - did the bridge change?"
    assert called - registered == set(), (
        f"the MCP tools call names the bridge does not register: "
        f"{sorted(called - registered)}")
    assert {name for name in called
            if not name.startswith(python_surface.SDK_PREFIXES)} == set(), (
        f"the MCP tools call outside their namespaces: {sorted(called)}")


def test_the_groups_do_not_overlap():
    classes, functions, _ = _surface()
    overlap = sorted(set(classes) & set(functions))
    assert not overlap, (
        f"these names are both a type and a function on the module: {overlap}. The groups are "
        "meant to be distinguishable by their caller")


def test_every_bound_name_is_a_snake_case_identifier():
    _, functions, _ = _surface()
    bad = sorted(name for name in functions
                 if not re.fullmatch(r"[a-z][a-z0-9]*(?:_[a-z0-9]+)*", name))
    assert not bad, f"bound names that are not snake_case: {bad}"


def test_the_loader_recognises_the_module_by_a_name_the_module_binds():
    """The Python loader must not depend on a name a refactor can delete."""
    source = (ROOT / LOADER).read_text(encoding="utf-8")
    declared = re.search(r"LOADER_MARKERS\s*=\s*\(([^)]*)\)", source)
    assert declared, "the loader no longer declares its markers as LOADER_MARKERS"
    markers = set(re.findall(r"'(\w+)'|\"(\w+)\"", declared.group(1)))
    markers = {name for pair in markers for name in pair if name}
    _, functions, _ = _surface()
    bound = markers & set(functions)
    assert bound, (
        f"the loader recognises the module by {sorted(markers)}, none of which the module binds "
        f"({sorted(functions)}); a deleted marker silently disables every optional binding")


def test_the_module_installs_the_two_groups_in_order():
    calls = GROUP_CALL.findall(MODULE.read_text(encoding="utf-8-sig"))
    assert calls == list(python_surface.BINDING_GROUPS), (
        f"the module installs {calls}; expected {list(python_surface.BINDING_GROUPS)} - host "
        "support first, then the dynamic registry")
