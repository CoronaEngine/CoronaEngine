"""Build an unrelated native module through the same path as bundled plugins."""

import json
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


TOOLS = Path(__file__).resolve().parents[1]


@pytest.mark.skipif(not shutil.which("cmake"), reason="CMake is unavailable")
def test_external_plugin_build_and_deployment(tmp_path):
    plugin = tmp_path / "external" / "clock"
    plugin.mkdir(parents=True)
    (tmp_path / "CoronaEngine.default.json").write_text("{}", encoding="utf-8")
    (tmp_path / "main.c").write_text("""
#include <string.h>
int main(int argc, char** argv) {
    return argc != 2 || strcmp(CORONA_SCRIPT_PLUGINS, argv[1]) != 0;
}
""", encoding="utf-8")
    (tmp_path / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(PluginDiscovery C)
set(CORONA_BUILD_TOOLS_DIR "{TOOLS.as_posix()}")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
include("${{CORONA_BUILD_TOOLS_DIR}}/cmake/corona_plugins.cmake")
corona_add_plugins()
add_executable(host main.c)
set_target_properties(host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/bin/$<CONFIG>")
corona_deploy_plugins(host)
""", encoding="utf-8")
    (plugin / "plugin.json").write_text(json.dumps({
        "name": "clock", "target": "clock_module", "script_cli": True,
        "startup": {"required": False, "options": {"interval": 10}},
    }), encoding="utf-8")
    (plugin / "clock.c").write_text("int tick(void) { return 1; }\n", encoding="utf-8")
    (plugin / "CMakeLists.txt").write_text("""
add_library(clock_module MODULE clock.c)
set_target_properties(clock_module PROPERTIES OUTPUT_NAME custom_clock)
""", encoding="utf-8")

    def build(name, *args):
        out = tmp_path / name
        subprocess.run(["cmake", "-S", tmp_path, "-B", out, "-DCMAKE_BUILD_TYPE=Release",
                        f"-DCORONA_PLUGIN_ROOT={plugin.parent.as_posix()}", *args], check=True)
        subprocess.run(["cmake", "--build", out, "--config", "Release", "--target", "host"],
                       check=True)
        return out / "bin/Release"

    exe = "host.exe" if sys.platform == "win32" else "host"
    dest = build("enabled")
    subprocess.run([dest / exe, "clock"], check=True)
    assert any(p.suffix in {".dll", ".so", ".dylib"}
               for p in (dest / "plugins/clock").glob("custom_clock.*"))
    config = dest / "CoronaEngine.json"
    assert json.loads(config.read_text(encoding="utf-8"))["plugins"] == [{
        "name": "clock", "path": "plugins/clock/custom_clock", "enabled": True,
        "required": False, "options": {"interval": 10},
    }]
    config.write_text('{"plugins":[]}', encoding="utf-8")
    build("enabled")
    assert config.read_text(encoding="utf-8") == '{"plugins":[]}'
    dest = build("disabled", "-DCORONA_ENABLE_CLOCK=OFF")
    subprocess.run([dest / exe, ""], check=True)
    assert not (dest / "plugins").exists()
    assert not json.loads((dest / "CoronaEngine.json").read_text(encoding="utf-8")).get("plugins")


def test_package_hooks_come_only_from_selected_sources(tmp_path):
    root = tmp_path / "external"
    output = tmp_path / "bin"
    dest = tmp_path / "runtime"
    for folder in (root / "custom", root / "unused", output / "plugins/custom"):
        folder.mkdir(parents=True)
    player = {"project": "corona.project/1", "required_files": ["data.ini"]}
    (root / "custom/plugin.json").write_text(json.dumps({
        "name": "custom", "target": "custom_module", "player": player,
    }))
    (root / "custom/data.ini").write_text("plugin data")
    (root / "custom/package.cmake").write_text(
        'corona_package_file("data.ini" "${CMAKE_CURRENT_LIST_DIR}/data.ini")')
    for path in (root / "unused", output / "plugins/custom"):
        (path / "package.cmake").write_text('message(FATAL_ERROR "wrong hook")')
    (output / "corona_engine.exe").touch()
    (output / "plugins/custom/renamed.dll").touch()
    install = tmp_path / "install.cmake"
    install.write_text(
        'cmake_minimum_required(VERSION 3.24)\n'
        f'set(CORONA_BUILD_TOOLS_DIR "{TOOLS.as_posix()}")\n'
        f'set(CORONA_PLUGIN_ROOT "{root.as_posix()}")\n'
        f'set(CORONA_PLAYER_BUILD_OUTPUT "{output.as_posix()}")\n'
        f'set(CMAKE_INSTALL_PREFIX "{dest.as_posix()}")\n'
        'set(CORONA_PLUGIN_NAMES custom)\n'
        'set(CORONA_PLUGIN_FILE_custom renamed.dll)\n'
        'set(CORONA_PLAYER_EXECUTABLE corona_engine.exe)\n'
        'set(CORONA_PLAYER_TEMPLATE_DIR "${CORONA_BUILD_TOOLS_DIR}/packaging/player")\n'
        'include("${CORONA_BUILD_TOOLS_DIR}/cmake/corona_player_install.cmake")\n')
    subprocess.run(["cmake", "-P", install], check=True)
    manifest = json.loads((dest / "runtime-manifest.json").read_text(encoding="utf-8"))
    assert manifest["plugins"] == [{
        "name": "custom", "module": "plugins/custom/renamed.dll", "player": player,
    }]
    assert (dest / "data.ini").read_text() == "plugin data"
    assert "data.ini" in {item["path"] for item in manifest["files"]}
    (output / "plugins/custom/renamed.dll").unlink()
    result = subprocess.run(["cmake", "-P", install], capture_output=True)
    assert result.returncode and b"Missing plugin module" in result.stderr
