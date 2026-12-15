"""Dependencies stay pinned as shallow Git submodules in separate directories."""

from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

EXPECTED = {
    "Horizon": "https://github.com/CoronaEngine/Horizon.git",
    "CoronaEditor": "https://github.com/CoronaEngine/CoronaEditor.git",
}
EXPECTED_THIRD_PARTY = {
    "ktm", "pfr", "spirv-cross", "spirv-tools", "spirv-headers", "volk",
    "vulkan-headers", "vulkan-loader", "vulkan-memory-allocator", "quill",
    "tinybvh", "tracy", "fmt", "xxhash", "assimp", "stb", "nanobind", "sdl",
    "imgui", "enet", "miniaudio", "nlohmann_json", "tinyexr", "meshoptimizer",
    "astc-encoder", "entt", "cxxopts", "glfw",
}


def _git(*args: str) -> str:
    result = subprocess.run(
        ("git", "-C", str(ROOT), *args), capture_output=True, text=True, check=False,
    )
    assert result.returncode == 0, result.stderr
    return result.stdout.strip()


def _not_ignored(path: str) -> bool:
    ignored = subprocess.run(
        ("git", "-C", str(ROOT), "check-ignore", "--no-index", path),
        capture_output=True, text=True, check=False,
    )
    return ignored.returncode == 1 and not ignored.stdout.strip()


def test_source_submodules_are_registered_with_shallow_clones():
    for name, url in EXPECTED.items():
        assert _git("config", "-f", ".gitmodules", "--get", f"submodule.{name}.path") == name
        assert _git("config", "-f", ".gitmodules", "--get", f"submodule.{name}.url") == url
        assert _git("config", "-f", ".gitmodules", "--get", f"submodule.{name}.shallow") == "true"


def test_third_party_dependencies_are_registered_under_their_own_directory():
    for name in sorted(EXPECTED_THIRD_PARTY):
        key = f"third_party/{name}"
        assert _git("config", "-f", ".gitmodules", "--get", f"submodule.{key}.path") == key
        assert _git("config", "-f", ".gitmodules", "--get", f"submodule.{key}.shallow") == "true"


def test_source_submodules_are_gitlinks_not_ignored():
    for name in (*EXPECTED, *(f"third_party/{name}" for name in EXPECTED_THIRD_PARTY)):
        entry = _git("ls-files", "--stage", "--", name)
        assert entry.startswith("160000 "), entry
        assert _not_ignored(name), name


def test_conan_is_no_longer_part_of_the_build_configuration():
    for relative in ("build_tools/conanfile.py", "build_tools/conan_cache.py", "build_tools/conan"):
        assert not (ROOT / relative).exists(), relative
