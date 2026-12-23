from __future__ import annotations

import json
from pathlib import Path

from build_tools import horizon_package


def _source_state() -> dict[str, str]:
    return {"head": "abc123", "dirty": "clean", "layout": str(horizon_package.PACKAGE_LAYOUT_VERSION)}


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
    config = prefix / "lib" / "cmake" / "Horizon" / "HorizonConfig.cmake"
    config.parent.mkdir(parents=True)
    config.write_text("# package\n", encoding="utf-8")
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
    monkeypatch.setattr(
        horizon_package, "run_command",
        lambda command, **kwargs: calls.append((list(command), kwargs)),
    )

    prefix = horizon_package.ensure_horizon_package(root, "RelWithDebInfo")
    assert prefix == horizon_package.horizon_package_prefix(root, "RelWithDebInfo")
    assert [call[0][0] for call in calls] == ["cmake", "cmake", "cmake"]
    configure = calls[0][0]
    assert "-DCMAKE_POSITION_INDEPENDENT_CODE=ON" in configure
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
