from __future__ import annotations

import json
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from threading import Barrier

import pytest

from build_tools import horizon_package


def _source_state() -> dict[str, str]:
    return {"head": "abc123", "dirty": "clean", "layout": str(horizon_package.PACKAGE_LAYOUT_VERSION)}


def _write_installation(prefix: Path) -> None:
    for artifact in horizon_package._required_artifacts(prefix):
        artifact.parent.mkdir(parents=True, exist_ok=True)
        artifact.touch()


def test_package_paths_follow_configuration(tmp_path: Path) -> None:
    root = tmp_path / "engine"
    root.mkdir()
    assert horizon_package.horizon_package_root(root, "RelWithDebInfo") == (
        root / ".workspace" / "horizon-package" / "relwithdebinfo"
    )
    assert horizon_package.horizon_package_prefix(root, "Debug") == (
        root / ".workspace" / "horizon-package" / "debug" / "prefix"
    )


def test_ensure_horizon_package_reuses_matching_stamp(tmp_path: Path, monkeypatch) -> None:
    root = tmp_path / "engine"
    horizon = root / "Horizon"
    horizon.mkdir(parents=True)
    (horizon / "CMakeLists.txt").write_text("project(Horizon)\n", encoding="utf-8")
    prefix = horizon_package.horizon_package_prefix(root, "RelWithDebInfo")
    _write_installation(prefix)
    package_root = horizon_package.horizon_package_root(root, "RelWithDebInfo")
    horizon_package._stamp_path(package_root).write_text(
        json.dumps({"source": _source_state(), "configuration": "RelWithDebInfo"}),
        encoding="utf-8",
    )
    monkeypatch.setattr(horizon_package, "_source_state", lambda _horizon: _source_state())
    monkeypatch.setattr(
        horizon_package, "run_command",
        lambda *args, **kwargs: (_ for _ in ()).throw(AssertionError("package should be reused")),
    )

    assert horizon_package.ensure_horizon_package(root, "RelWithDebInfo") == prefix


def test_ensure_horizon_package_builds_installable_package(tmp_path: Path, monkeypatch) -> None:
    root = tmp_path / "engine"
    horizon = root / "Horizon"
    horizon.mkdir(parents=True)
    (horizon / "CMakeLists.txt").write_text("project(Horizon)\n", encoding="utf-8")
    (root / ".venv").mkdir()
    (root / ".venv" / "pyvenv.cfg").write_text("home = python\n", encoding="utf-8")

    monkeypatch.setattr(horizon_package, "_source_state", lambda _horizon: _source_state())
    monkeypatch.setattr(horizon_package, "visual_studio_environment", lambda: {"PATH": "env"})
    monkeypatch.setattr(
        horizon_package.shutil, "which",
        lambda name: {"cmake": "cmake", "ninja": "ninja"}.get(name),
    )
    calls = []
    def run(command, **kwargs):
        calls.append((list(command), kwargs))
        if command[1] == "--install":
            _write_installation(Path(command[command.index("--prefix") + 1]))

    monkeypatch.setattr(horizon_package, "run_command", run)

    prefix = horizon_package.ensure_horizon_package(root, "RelWithDebInfo")
    assert prefix == horizon_package.horizon_package_prefix(root, "RelWithDebInfo")
    assert [call[0][0] for call in calls] == ["cmake", "cmake", "cmake"]
    configure = calls[0][0]
    assert "-DCMAKE_POSITION_INDEPENDENT_CODE=ON" in configure
    assert "-DHORIZON_BUILD_ENGINE=ON" in configure
    assert "-DHORIZON_DEV_TARGET_FAMILY=engine" in configure
    assert "-DHORIZON_BUILD_OCARINA=ON" in configure
    assert not any(arg.startswith("-DHORIZON_BUILD_TOOLS=") for arg in configure)
    assert "-DHORIZON_INSTALL_PACKAGE=ON" in configure
    assert "--target" in calls[1][0]
    assert "HorizonPackageArtifacts" in calls[1][0]
    assert calls[2][0][1] == "--install"
    assert "--prefix" in calls[2][0]
    stamp = json.loads(
        horizon_package._stamp_path(
            horizon_package.horizon_package_root(root, "RelWithDebInfo")
        ).read_text(encoding="utf-8")
    )
    assert stamp["source"] == _source_state()
    assert stamp["configuration"] == "RelWithDebInfo"


def test_package_cache_invalidated_by_source_layout_and_missing_tool(tmp_path: Path) -> None:
    root = horizon_package.horizon_package_root(tmp_path, "Release")
    prefix = root / "prefix"
    _write_installation(prefix)
    stamp = horizon_package._stamp_path(root)
    stamp.write_text(json.dumps({"source": _source_state(), "configuration": "Release"}))
    assert horizon_package._package_is_current(root, _source_state(), "Release")
    for change in ({"head": "another"}, {"dirty": "edited"}, {"layout": "2"}):
        assert not horizon_package._package_is_current(root, _source_state() | change, "Release")
    assert not horizon_package._package_is_current(root, _source_state(), "Debug")
    for invalid in ("{", "null", "[]"):
        stamp.write_text(invalid)
        assert not horizon_package._package_is_current(root, _source_state(), "Release")
    stamp.write_text(json.dumps({"source": _source_state(), "configuration": "Release"}))
    builtin = prefix / "bin" / "slang" / "slang_device_math.slang"
    builtin.unlink()
    assert not horizon_package._package_is_current(root, _source_state(), "Release")
    builtin.touch()
    next((prefix / "bin").glob("ocarina_shader_header*")).unlink()
    assert not horizon_package._package_is_current(root, _source_state(), "Release")


def test_partial_install_cannot_leave_a_valid_stamp(tmp_path: Path, monkeypatch) -> None:
    (tmp_path / "Horizon").mkdir()
    (tmp_path / "Horizon" / "CMakeLists.txt").touch()
    root = horizon_package.horizon_package_root(tmp_path, "Release")
    prefix = root / "prefix"
    _write_installation(prefix)
    stamp = horizon_package._stamp_path(root)
    stamp.write_text(json.dumps({"source": _source_state() | {"layout": "2"}, "configuration": "Release"}))
    legacy = prefix / "lib" / "cmake" / "Horizon" / "HeliconShaderCompile.cmake"
    legacy.touch()
    monkeypatch.setattr(horizon_package, "_source_state", lambda _: _source_state())
    monkeypatch.setattr(horizon_package, "visual_studio_environment", lambda: {})

    def partial_install(command, **kwargs):
        if command[1] == "--install":
            assert not stamp.exists()
            assert not legacy.exists()
            _write_installation(prefix)
            (legacy.parent / "OcarinaShaderLibrary.cmake").unlink()

    monkeypatch.setattr(horizon_package, "run_command", partial_install)
    with pytest.raises(RuntimeError, match="OcarinaShaderLibrary"):
        horizon_package.ensure_horizon_package(tmp_path, "Release")
    assert not stamp.exists()


def test_concurrent_consumers_share_one_install(tmp_path: Path, monkeypatch) -> None:
    (tmp_path / "Horizon").mkdir()
    (tmp_path / "Horizon" / "CMakeLists.txt").touch()
    monkeypatch.setattr(horizon_package, "_source_state", lambda _: _source_state())
    monkeypatch.setattr(horizon_package, "visual_studio_environment", lambda: {})
    prefix = horizon_package.horizon_package_prefix(tmp_path, "Release")
    calls = []

    def run(command, **kwargs):
        calls.append(command[1])
        if command[1] == "--install":
            _write_installation(prefix)

    monkeypatch.setattr(horizon_package, "run_command", run)
    ready = Barrier(2)

    def consumer():
        ready.wait(timeout=10)
        return horizon_package.ensure_horizon_package(tmp_path, "Release")

    with ThreadPoolExecutor(max_workers=2) as pool:
        futures = [pool.submit(consumer) for _ in range(2)]
        assert [f.result() for f in futures] == [prefix, prefix]
    assert calls == ["-S", "--build", "--install"]
