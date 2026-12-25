"""Exercise the host's incremental deployment without compiling Vision."""

from pathlib import Path
import shutil
import subprocess

import pytest


def test_retired_vision_files_are_removed_from_both_search_paths(tmp_path):
    cmake = shutil.which("cmake")
    if not cmake or not shutil.which("ninja"):
        pytest.skip("Vision deployment check requires CMake and Ninja")

    modules = Path(__file__).resolve().parents[1] / "cmake"
    (tmp_path / "CMakeLists.txt").write_text(
        f"""cmake_minimum_required(VERSION 3.29)
project(Cleanup LANGUAGES NONE)
list(APPEND CMAKE_MODULE_PATH "{modules.as_posix()}")
include(corona_engine_app)
set(CMAKE_SHARED_LIBRARY_PREFIX "lib")
set(CMAKE_SHARED_LIBRARY_SUFFIX ".dylib")
set(CMAKE_SHARED_MODULE_PREFIX "lib")
set(CMAKE_SHARED_MODULE_SUFFIX ".so")
add_library(vision-base SHARED IMPORTED)
add_library(vision-sensor-thin_lens MODULE IMPORTED)
add_executable(host IMPORTED)
set_property(TARGET vision-base PROPERTY IMPORTED_LOCATION "${{CMAKE_SOURCE_DIR}}/libs/libvision-base.dylib")
set_property(TARGET vision-sensor-thin_lens PROPERTY IMPORTED_LOCATION "${{CMAKE_SOURCE_DIR}}/plugins/libvision-sensor-thin_lens.so")
set_property(TARGET host PROPERTY IMPORTED_LOCATION "${{CMAKE_SOURCE_DIR}}/host dir/engine")
add_custom_target(deploy)
corona_remove_retired_vision_files(deploy host)
""", encoding="utf-8")

    libraries = {"libvision-window.dylib", "libvision-UI.dylib"}
    plugins = {"libvision-sensor-pinhole.so", "libvision-filter-box.so",
               "libvision-tonemapper-impl.so", "libvision-warper-alias2d.so"}
    keep = {"libvision-base.dylib", "libvision-sensor-thin_lens.so", "libvision-window-backup.dylib"}
    paths = {"libs": libraries, "plugins": plugins, "host dir": libraries | plugins}
    for folder, retired in paths.items():
        (tmp_path / folder).mkdir()
        for name in retired | keep:
            (tmp_path / folder / name).touch()

    build = tmp_path / "build"
    subprocess.run([cmake, "-S", tmp_path, "-B", build, "-G", "Ninja"], check=True, timeout=60)
    for _ in range(2):
        subprocess.run([cmake, "--build", build, "--target", "deploy"], check=True, timeout=60)
        for folder in paths:
            assert {path.name for path in (tmp_path / folder).iterdir()} == keep
