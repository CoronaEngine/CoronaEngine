"""Guard the Slang SDK packaging rules that only bite on Linux and macOS.

The recipe ships prebuilt SDK archives, so the Windows path can look healthy while
Linux and macOS break at link time. Both behaviours tested here are invisible on
Windows: the per-platform asset table, and the symlink stubs that Python's
zipfile leaves behind when extracting the SDK.
"""

import importlib.util
from pathlib import Path
import zipfile

import pytest

pytest.importorskip("conan")

RECIPE = Path(__file__).resolve().parents[1] / "conan" / "recipes" / "slang" / "conanfile.py"

SIXTY_FOUR_HEX = 64


def load_recipe():
    spec = importlib.util.spec_from_file_location("slang_recipe_under_test", RECIPE)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build_sdk_zip(path: Path) -> None:
    """Write an archive shaped like the Slang SDK: one library plus an alias."""
    alias = zipfile.ZipInfo("lib/libslang-compiler.so")
    alias.create_system = 3  # unix, so external_attr carries the file mode
    alias.external_attr = 0o120777 << 16  # S_IFLNK | 0777
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr("lib/libslang-compiler.so.0.2026.11", b"\x7fELF" + b"\0" * 4096)
        archive.writestr(alias, "libslang-compiler.so.0.2026.11")
        archive.writestr("lib/libgfx.so.0", b"\x7fELF" + b"\0" * 128)
        archive.writestr("include/slang.h", "// header\n")


def test_asset_table_covers_every_supported_platform():
    module = load_recipe()
    expected = {
        ("Windows", "x86_64"): "windows-x86_64",
        ("Windows", "armv8"): "windows-aarch64",
        ("Linux", "x86_64"): "linux-x86_64-glibc-2.28",
        ("Macos", "armv8"): "macos-aarch64",
        ("Macos", "x86_64"): "macos-x86_64",
    }
    actual = {key: value[0] for key, value in module.SlangConan._assets.items()}
    assert actual == expected
    for suffix, sha256 in module.SlangConan._assets.values():
        assert len(sha256) == SIXTY_FOUR_HEX, f"{suffix}: sha256 must be a full digest"
        int(sha256, 16)


def test_zip_symlink_stubs_become_real_libraries(tmp_path):
    module = load_recipe()
    archive = tmp_path / "sdk.zip"
    build_sdk_zip(archive)

    sdk = tmp_path / "sdk"
    with zipfile.ZipFile(archive) as bundle:
        bundle.extractall(sdk)  # exactly what conan's get() does

    lib = sdk / "lib"
    alias = lib / "libslang-compiler.so"
    target = lib / "libslang-compiler.so.0.2026.11"
    assert not alias.read_bytes().startswith(b"\x7fELF"), "zipfile should leave a stub behind"

    module.materialize_sdk_aliases(str(lib))

    assert alias.read_bytes().startswith(b"\x7fELF")
    assert alias.read_bytes() == target.read_bytes()
    # A versioned library that is not an alias must stay byte-identical in size.
    assert (lib / "libgfx.so.0").stat().st_size == len(b"\x7fELF") + 128
    # Files outside lib/ are never inspected.
    assert (sdk / "include" / "slang.h").read_text() == "// header\n"
