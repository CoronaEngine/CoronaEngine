"""Rules about the Python face: what it may reach, and what the module must keep installing.

There are two Python surfaces and no third: the host support entries the embedded runtime calls,
and the process-wide dynamic registry, which the native module re-exports as namespaces
and reflected objects consumed by the MCP tools.
"""
import ast
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

import python_surface

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "plugins/python/src/python/corona_engine_module.cpp"
LOADER = "embedded_python/host/native.py"
MCP_DIR = ROOT / "embedded_python/mcp_server"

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

# The retired editor scene operations and JSON manifest both bypass the dynamic registry.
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
    "_invoke_cpp_editor_api",
    "_invoke_cpp_script_api",
    "CoronaEditorApi",
    "manifest_adapter",
    "_invoke_manifest",
)


def _native_sources(pattern: str):
    for root in (ROOT / "src", ROOT / "plugins"):
        yield from root.rglob(pattern)


def _discover_binding_sources() -> list[str]:
    found = []
    for path in sorted(_native_sources("*")):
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


def test_no_manifest_symbol_survives_in_cpp():
    retired = re.compile(
        r"\b(?:EditorApiRegistry|NativeApiRegistry|NativeHandlerFn|NativeMethodTable|"
        r"kEditorApiMethods|kEditorApiEvents|register_builtin_native_api_handlers|"
        r"dispatch_method|_invoke_cpp_editor_api|_invoke_cpp_script_api|EditorApiCallbackRegistry)\b"
    )
    hits = []
    for path in _native_sources("*"):
        if path.suffix in {".cpp", ".h"} and path.is_file():
            for symbol in retired.findall(path.read_text(encoding="utf-8-sig", errors="replace")):
                hits.append(f"{path.relative_to(ROOT)}:{symbol}")
    assert not hits, f"retired manifest symbols came back: {hits}"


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
    assert not offenders, f"Python references retired scene operations or manifest APIs: {offenders}"

    for retired in ("cef_scene_operations.h", "editor_operation_table.h"):
        assert not list(_native_sources(retired)), f"{retired} came back"


def test_mcp_uses_reflected_objects_without_string_dispatch():
    paths = sorted(MCP_DIR.glob("*.py"))
    assert MCP_DIR / "tools.py" in paths
    for path in paths:
        tree = ast.parse(path.read_text(encoding="utf-8"))
        for node in ast.walk(tree):
            if isinstance(node, ast.ImportFrom):
                assert node.module != "bridge", path
                if node.module == "host.native":
                    assert not {"call", "functions"}.intersection(a.name for a in node.names), path
            elif isinstance(node, ast.Import):
                assert all(a.name != "bridge" for a in node.names), path
            elif isinstance(node, ast.Call):
                assert ast.unparse(node.func) not in {"native.call", "native.functions"}, path
                if isinstance(node.func, ast.Attribute):
                    assert node.func.attr not in {"dynamic_call", "dynamic_functions"}, path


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
