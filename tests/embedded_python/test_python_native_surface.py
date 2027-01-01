"""Native modules expose the SDK by reflection and inject a private runtime context."""
import ast
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

import python_surface

from script_paths import ROOT, SCRIPTS
MODULE = ROOT / "plugins/python/src/python/corona_engine_module.cpp"
LOADER = SCRIPTS / "host/native.py"
MCP_DIR = SCRIPTS / "mcp_server"

# Business functions must not bypass the registry, even with a different module variable.
BINDS = re.compile(r"\.\s*def(?:_submodule|_static|_prop_rw|_rw|_ro)?\s*\(|\bclass_\s*<|PyModule_AddFunctions?\s*\(")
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


def test_module_uses_only_automatic_bindings():
    sources = list(MODULE.parents[1].rglob("*"))
    manual = [str(path.relative_to(ROOT)) for path in sources
              if path.suffix in {".h", ".cpp", ".hpp"} and BINDS.search(path.read_text(encoding="utf-8-sig"))]
    assert not manual, f"handwritten bindings bypass reflection: {manual}"
    for path in sources:
        if path.suffix in {".h", ".cpp", ".hpp"} and path.name != "dynamic_bindings.cpp":
            assert "cpp_function" not in path.read_text(encoding="utf-8-sig"), path
    assert GROUP_CALL.findall(MODULE.read_text(encoding="utf-8-sig")) == ["install_dynamic_bindings"]


def test_loader_and_module_use_reflection():
    source = LOADER.read_text(encoding="utf-8")
    assert 'LOADER_MARKERS = ("__reflection__",)' in source
    for file in (MODULE, MODULE.with_name("dynamic_bindings.cpp")):
        names = set(re.findall(r'"(\w+)"', file.read_text(encoding="utf-8-sig")))
        assert not names.intersection(python_surface.ABSENT_MODULE_NAMES)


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
    for path in sorted(SCRIPTS.rglob("*.py")):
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
