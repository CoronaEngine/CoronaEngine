"""Guard the CEF distribution table and its per-platform link metadata.

Linking CEF is platform specific: Windows and Linux link a libcef from Release/ or
Debug/, while macOS links a framework and has no library at all. Getting that wrong
only fails on the platform that is not being developed on.
"""

import importlib.util
from pathlib import Path
import types

import pytest

pytest.importorskip("conan")

RECIPE = Path(__file__).resolve().parents[1] / "conan" / "recipes" / "cef-binary" / "conanfile.py"


def load_recipe():
    spec = importlib.util.spec_from_file_location("cef_recipe_under_test", RECIPE)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def configure(os_name, arch="x86_64"):
    recipe = load_recipe().CefBinaryConan()
    recipe.settings = types.SimpleNamespace(os=os_name, arch=arch)
    return recipe


def test_asset_table_covers_the_supported_platforms():
    module = load_recipe()
    expected = {
        ("Windows", "x86_64"): "windows64",
        ("Linux", "x86_64"): "linux64",
        ("Macos", "armv8"): "macosarm64",
    }
    actual = {key: value[0] for key, value in module.CefBinaryConan._assets.items()}
    assert actual == expected
    for suffix, sha256 in module.CefBinaryConan._assets.values():
        assert len(sha256) == 64, f"{suffix}: expected a full sha256"
        int(sha256, 16)


@pytest.mark.parametrize("os_name", ["Windows", "Linux"])
def test_non_macos_packages_link_a_libcef(os_name):
    recipe = configure(os_name)
    recipe.package_info()
    cpp_info = recipe.cpp_info
    assert list(cpp_info.libdirs) == ["Release", "Debug"]
    assert list(cpp_info.bindirs) == ["Release", "Debug"]
    assert not cpp_info.frameworks
    assert list(cpp_info.includedirs) == ["include"]


def test_macos_packages_the_framework_instead_of_a_library():
    recipe = configure("Macos", arch="armv8")
    recipe.package_info()
    cpp_info = recipe.cpp_info
    assert cpp_info.frameworks == ["Chromium Embedded Framework"]
    assert list(cpp_info.frameworkdirs) == ["Release"]
    assert list(cpp_info.libdirs) == []
    assert list(cpp_info.bindirs) == []


def test_unsupported_profiles_are_rejected_with_the_supported_list():
    recipe = configure("Linux", arch="armv8")
    with pytest.raises(Exception) as error:
        recipe.validate()
    message = str(error.value)
    assert "Linux/armv8" in message
    assert "Macos/armv8" in message
