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
    "host/html",
    "host/panels",
    "host/script",
    "host/plugin_host",
    "cef/",
    "nanobind",
    "Python.h",
)
PLUGIN_FORBIDDEN_INCLUDES = (
    "core/",
    "kernel/",
    "systems/",
    "services/",
    "utils/",
    "resource/",
    "vision/",
    "horizon/",
    "host/ui",
    "host/html",
    "host/panels",
    "host/editor",
    "host/plugin_host",
    "cef/",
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


def test_ui_module_does_not_reach_script_or_html():
    ui = REPO_ROOT / "src/host/ui"
    found = _violations(
        ui,
        ("host/script", "cef/", "cef_", "html/", "html_", "game_launch.h"),
    )
    assert not found, "the UI module includes script or HTML code:\n" + "\n".join(found)
    for path in _files(ui):
        assert not re.search(r"\bHtmlService\b|\bHtml::", _text(path)), path

    cmake = _text(REPO_ROOT / "src/host/ui/CMakeLists.txt")
    for token in (
        "corona_engine_module.cpp",
        "corona::html",
        "corona_html_service",
        "CEF_",
        "CORONA_ENABLE_CEF",
        "libcef",
        "corona::system::script",
        "Python::Python",
        "nanobind-static",
        "corona::python::runtime",
    ):
        assert token not in cmake, f"the UI module still owns {token}"


def test_window_and_image_events_are_backend_independent():
    common = REPO_ROOT / "src/systems/common"
    messages = list(_files(common / "window"))
    messages += [common / "image" / name for name in ("presentation_events.h", "image_source.h")]
    for path in messages:
        for include in _includes(path):
            assert not any(token in include for token in (
                "host/", "SDL", "cef/", "horizon/", "vulkan/", "core/gpu.h",
                "systems/display", "systems/optics", "image_reader.h", "published_image.h",
            )), (path, include)
    assert not list(_files(REPO_ROOT / "src/host/panels"))


def test_window_input_is_independent_of_presentation():
    ui = REPO_ROOT / "src/host/ui"
    for name in (
        "window_input.h", "window_input.cpp", "sdl/sdl_utils.h", "sdl/sdl_utils.cpp",
        "sdl/sdl_window_geometry.h", "sdl/sdl_window_geometry.cpp",
    ):
        for include in _includes(ui / name):
            for token in ("imgui", "panel_manager", "panel_content", "vulk/", "vulkan/", "html/"):
                assert token not in include.lower(), (name, include)


def test_window_lifecycle_stays_in_sdl():
    ui = REPO_ROOT / "src/host/ui"
    found = _violations(ui / "sdl", ("imgui", "vulk/", "vulkan/", "host/html", "cef/"))
    assert not found, "SDL window management includes presentation code:\n" + "\n".join(found)


def test_sdl_shell_does_not_render():
    ui = REPO_ROOT / "src/host/ui"
    found = _violations(ui, (
        "imgui", "vulk/", "vulkan/", "core/gpu.h", "horizon/gfx/",
        "systems/display/", "systems/optics/", "systems/common/image/",
        "cpu_frame_mailbox.h", "cpu_ui_frame.h", "host/panels",
    ))
    assert not found, "SDL UI includes renderer code:\n" + "\n".join(found)
    for name in ("imgui", "vulk", "shaders"):
        assert not (ui / name).exists(), f"obsolete UI backend {name} reintroduced"
    for path in _files(ui):
        assert not re.search(
            r"\b(UiViewId|CpuFrameReader|DisplaySystem|OpticsSystem|PanelManager|PanelContent|ImageSource)\b",
            _text(path),
        ), path
    cmake = _text(ui / "CMakeLists.txt").lower()
    for token in ("imgui", "vulkan", "corona-gpu-runtime", "corona::system::display", "corona_image_reader", "horizon::horizon"):
        assert token not in cmake, f"SDL UI links {token}"


def test_build_has_no_legacy_gui_dependency():
    for name in (".gitmodules", "CMakeLists.txt", "build_tools/cmake/corona_third_party.cmake",
                 "build_tools/cmake/corona_engine_app.cmake", "src/vision/CMakeLists.txt",
                 "src/sdk/CMakeLists.txt"):
        for token in ("imgui", "glfw", "vision-window", "ui_quad"):
            assert token not in _text(REPO_ROOT / name).lower(), (name, token)


def test_html_service_is_independent_of_native_ui():
    root = REPO_ROOT / "src/host/html"
    found = _violations(
        root,
        ("host/ui", "SDL", "imgui", "vulkan/", "core/gpu.h", "systems/display"),
    )
    assert not found, "HTML service includes presentation code:\n" + "\n".join(found)

    # Public headers are also consumed in builds without the CEF SDK.
    for path in root.glob("*.h"):
        for include in _includes(path):
            assert "cef/" not in include and "cef_" not in include, (path, include)

    cmake = _text(root / "CMakeLists.txt")
    for token in (
        "corona_add_system(",
        "corona::system::",
        "corona::engine",
        "corona_ui_system",
        "corona_image_reader",
        "corona-gpu-runtime",
        "corona::imgui",
        "SDL3::",
        "Vulkan::",
        "Horizon::Horizon",
    ):
        assert token not in cmake, f"the HTML service links {token}"


def test_html_service_only_consumes_host_script_bindings():
    root = REPO_ROOT / "src/host/html"
    found = _violations(root, ("services/reflection", "host/javascript", "CoronaEngineC.h"))
    assert not found, "HTML service reaches a binding implementation:\n" + "\n".join(found)
    cmake = _text(root / "CMakeLists.txt")
    for target in ("corona::reflection", "corona_reflection", "corona::javascript_binding"):
        assert target not in cmake, f"the HTML service links {target}"


def test_script_module_does_not_reach_ui_or_cef():
    found = _violations(REPO_ROOT / "src/host/script", ("host/ui", "host/html", "cef/"))
    assert not found, "the script module includes UI/CEF code:\n" + "\n".join(found)


def test_script_plugin_is_engine_independent():
    found = _violations(REPO_ROOT / "src/host/script", PLUGIN_FORBIDDEN_INCLUDES)
    assert not found, "the script plugin includes engine C++ headers:\n" + "\n".join(found)

    cmake = _text(REPO_ROOT / "src/host/script/CMakeLists.txt")
    for token in (
        "CoronaEngine",
        "corona::engine",
        "corona::sdk",
        "corona::host_services",
        "corona::dynamic_binding",
        "corona::reflection",
        "corona_reflection",
        "corona::system::ui",
        "corona::system::geometry",
        "corona::system::optics",
        "corona::resource::manager",
        "corona_script_system",
    ):
        assert token not in cmake, f"the script plugin still links {token}"
    assert "corona_python_plugin_core" in cmake
    assert "corona_python_plugin" in cmake


def test_host_composition_has_no_python_link_path():
    cmake = _text(REPO_ROOT / "build_tools/cmake/corona_engine_app.cmake")
    for token in (
        "corona::system::script",
        "Python::Python",
        "nanobind-static",
        "corona::python::runtime",
        "CORONA_ENABLE_PYTHON=$<BOOL",
    ):
        assert token not in cmake, f"the host still links or compiles Python through {token}"

    for relative in (
        "src/host/player_modules.cpp",
        "src/host/editor_modules.cpp",
        "src/host/host_modules.h",
        "src/host/host_modules.cpp",
        "src/host/main.cpp",
    ):
        text = _text(REPO_ROOT / relative)
        for token in ("CORONA_ENABLE_PYTHON", "host/script/"):
            assert token not in text, f"{relative} still contains {token}"

    assert not (REPO_ROOT / "src/host/script/script_host.cpp").exists()
    assert not (REPO_ROOT / "src/host/script/script_host.h").exists()


def test_plugin_host_does_not_own_python():
    cmake = _text(REPO_ROOT / "src/host/plugin_host/CMakeLists.txt")
    for token in (
        "corona_python_plugin_core",
        "corona::system::script",
        "Python::Python",
        "nanobind-static",
    ):
        assert token not in cmake, f"the generic plugin host owns {token}"


def test_public_include_directory_is_the_single_c_abi_header():
    entries = sorted(path.name for path in (REPO_ROOT / "include").iterdir() if path.is_file())
    assert entries == ["CoronaEngineC.h"], f"unexpected public headers: {entries}"
    header = _text(REPO_ROOT / "include/CoronaEngineC.h")
    assert "plugin_entry_fn" in header and "ABI_VERSION" in header
    assert "VALUE_LIST" in header and "VALUE_MAP" in header
    assert "json" not in header.lower(), "keep serialized formats out of the public ABI"
    assert "get_reflection_api" in header and "typedef struct reflection_api" in header
    assert re.findall(r"^ABI_API [^(]+ (\w+)\(", header, re.M) == ["get_engine_api"]
    assert "acquire_snapshot" in header and "release_result" in header
    for legacy in (
        "visit_functions", "visit_types", "invoke_id", "reflection_result_fn",
        "ce_", "cp_", "CE_", "CP_", "visit_dynamic_functions", "dynamic_call",
    ):
        assert not re.search(r"\b" + legacy, header), f"legacy ABI symbol: {legacy}"
    for token in ("#include <string>", "#include <vector>", "std::"):
        assert token not in header, f"the public C ABI header contains C++ token {token}"


def test_plugin_runtime_is_packaged_under_plugins():
    engine_app = _text(REPO_ROOT / "build_tools/cmake/corona_engine_app.cmake")
    assert "plugins/python" in engine_app
    assert "corona_python_plugin" in engine_app

    runtime_deps = _text(REPO_ROOT / "build_tools/cmake/corona_runtime_deps.cmake")
    assert "CORONA_DEPLOYS_PYTHON_RUNTIME" in runtime_deps
    assert "CORONA_DEPLOYS_PYTHON_RUNTIME" in _text(REPO_ROOT / "src/host/script/CMakeLists.txt")

    for relative in (
        "build_tools/cmake/corona_editor_install.cmake",
        "build_tools/cmake/corona_player_install.cmake",
        "build_tools/cmake/corona_deploy_cef.cmake",
    ):
        text = _text(REPO_ROOT / relative)
        assert "plugins" in text, f"{relative} does not package plugins"
        assert "python-runtime" not in text, f"{relative} still packages top-level python-runtime"

    assert "plugins/python" in _text(REPO_ROOT / "build_tools/export_game.py")


def test_sdk_reflection_is_host_independent():
    found = _violations(
        REPO_ROOT / "src/sdk/reflection",
        ("host/ui", "host/html", "host/script"),
    )
    assert not found, "SDK reflection includes host UI/script/editor code:\n" + "\n".join(found)

    cmake = _text(REPO_ROOT / "src/sdk/reflection/CMakeLists.txt")
    for token in ("CoronaEngine", "corona::system::ui", "corona::html", "corona::system::script"):
        assert token not in cmake, f"SDK reflection links {token}"


def test_display_and_image_producers_are_independent():
    display = REPO_ROOT / "src/systems/display"
    found = _violations(display, (
        "host/", "optics/", "vision/", "cef/", "SDL", "cpu_frame_mailbox.h", "cpu_ui_frame.h",
    ))
    for producer in ("src/host/html", "src/systems/optics"):
        root = REPO_ROOT / producer
        found.extend(_violations(root, ("display/", "display_system.h")))
        assert "corona::system::display" not in _text(root / "CMakeLists.txt")
    assert not found, "producer or display references its peer:\n" + "\n".join(found)
    for path in _files(display):
        assert not re.search(
            r"\b(OpticsSystem|HtmlSystem|HtmlService|UiViewId|CpuFrameReader|CameraDevice|get_system)\b",
            _text(path),
        ), path
    cmake = _text(display / "CMakeLists.txt")
    for token in ("corona::system::optics", "corona::system::ui", "corona::html", "corona_html_service"):
        assert token not in cmake, token


def test_core_library_does_not_link_optional_host_modules():
    cmake = _text(REPO_ROOT / "src/CMakeLists.txt")
    for token in (
        "corona::system::ui",
        "corona::html",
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
        r"host/ui/cef/",
        r"src/engine\.(?:cpp|h)",
        r"src/(?:scene_runtime|runtime_support|shared_data_hub|startup_config|game_launch)\.",
        r"src/main\.cpp",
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


def test_single_reflection_implementation():
    assert not (REPO_ROOT / "src/services/dynamic_binding").exists()
    retired = ("DynamicFunctionRegistry", "DynamicFuncDesc", "services/dynamic_binding/",
               "corona::dynamic_binding", "corona_dynamic_binding", "prepare_arguments(")
    for root in ("src", "tests", "build_tools"):
        for path in (REPO_ROOT / root).rglob("*"):
            if path.name != "CMakeLists.txt" and path.suffix not in {".cmake", ".h", ".cpp", ".hpp", ".cc"}:
                continue
            if path.is_file():
                source = _text(path)
                for marker in retired:
                    assert marker not in source, (path, marker)
