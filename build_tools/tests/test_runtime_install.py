"""Exercise the manifests and the installed payload, including the root group."""

import hashlib
import json
from pathlib import Path
import subprocess

import pytest


@pytest.mark.parametrize("kind,manifest", [
    ("editor", "manifest.json"),
    ("player", "runtime-manifest.json"),
])
def test_package_deploys_host_runtime_and_builtins(tmp_path: Path, kind: str, manifest: str):
    tools = Path(__file__).resolve().parents[1]
    output = tmp_path / "build output"
    dest = tmp_path / "installed"
    (output / "slang").mkdir(parents=True)
    files = ("corona_engine.exe", "corona-gpu-runtime.dll", "slang/slang_device_math.slang")
    for name in files:
        (output / name).write_bytes(name.encode())

    template = tools / "packaging" / kind
    if kind == "player":
        template = tmp_path / "player"
        template.mkdir()
        (template / "python-files.txt").write_text("# Empty fixture\n", encoding="utf-8")

    prefix = f"CORONA_{kind.upper()}"
    script = tmp_path / "install.cmake"
    script.write_text(
        'cmake_minimum_required(VERSION 4.0)\n'
        f'include("{tools.as_posix()}/cmake/corona_{kind}_install.cmake")\n',
        encoding="utf-8",
    )
    subprocess.run([
        "cmake", f"-DCMAKE_INSTALL_PREFIX={dest.as_posix()}",
        f"-DCORONA_BUILD_TOOLS_DIR={tools.as_posix()}",
        f"-D{prefix}_BUILD_OUTPUT={output.as_posix()}",
        f"-D{prefix}_TEMPLATE_DIR={template.as_posix()}",
        f"-D{prefix}_CONFIG=Release", "-P", str(script),
    ], check=True)
    rows = json.loads((dest / manifest).read_text(encoding="utf-8"))["files"]
    assert set(files) <= {row["path"] for row in rows}
    for row in rows:
        installed = (dest / row["path"]).read_bytes()
        assert len(installed) == row["bytes"]
        assert hashlib.sha256(installed).hexdigest() == row["sha256"]


@pytest.mark.parametrize("mode,expected", [
    ("local", b"local"),
    ("missing", None),
    ("disabled", None),
    ("shared", None),
    ("override", b"selected"),
])
def test_editor_bridge_provenance(tmp_path: Path, mode: str, expected: bytes | None):
    tools = Path(__file__).resolve().parents[1]
    tree = tmp_path / "build/examples/release"
    output = tree / "bin/Release"
    output.mkdir(parents=True)
    (output / "corona_engine.exe").write_bytes(b"host")
    name = "corona_python_bridge.dll"
    (output / name).write_bytes(b"stale")
    relative = Path("tests/examples/python_bridge/Release") / name
    if mode != "missing":
        (tree / relative).parent.mkdir(parents=True)
        (tree / relative).write_bytes(b"local")
    sibling = tmp_path / "build/tests/other" / relative
    sibling.parent.mkdir(parents=True)
    sibling.write_bytes(b"other build")
    override = tmp_path / "selected" / name
    override.parent.mkdir()
    override.write_bytes(b"selected")
    dest = tmp_path / "install"
    script = tmp_path / "stage.cmake"
    script.write_text(
        'cmake_minimum_required(VERSION 4.0)\n'
        f'include("{tools.as_posix()}/cmake/corona_editor_install.cmake")\n',
        encoding="utf-8",
    )
    subprocess.run([
        "cmake", f"-DCMAKE_INSTALL_PREFIX={dest.as_posix()}",
        f"-DCORONA_BUILD_TOOLS_DIR={tools.as_posix()}",
        f"-DCORONA_EDITOR_BUILD_OUTPUT={output.as_posix()}",
        f"-DCORONA_EDITOR_SOURCE_DIR={tmp_path.as_posix()}",
        f"-DCORONA_EDITOR_BINARY_DIR={tree.as_posix()}",
        f"-DCORONA_EDITOR_TEMPLATE_DIR={(tools / 'packaging/editor').as_posix()}",
        f"-DCORONA_EDITOR_PACKAGE_PYTHON_BRIDGE={int(mode != 'disabled')}",
        f"-DCORONA_EDITOR_SDK_SHARED={int(mode == 'shared')}",
        f"-DCORONA_EDITOR_PYTHON_BRIDGE_FILE={override.as_posix() if mode == 'override' else ''}",
        "-DCORONA_EDITOR_CONFIG=Release", "-P", str(script),
    ], check=True)
    rows = json.loads((dest / "manifest.json").read_text(encoding="utf-8"))["files"]
    assert (name in {row["path"] for row in rows}) == (expected is not None)
    assert ((dest / name).read_bytes() if (dest / name).exists() else None) == expected
