"""Check how Optics selects the web camera's presentation rectangle."""
from pathlib import Path
import shutil
import subprocess


def test_web_camera_viewport_uses_explicit_rect_or_full_surface(tmp_path):
    root = Path(__file__).resolve().parents[3]
    source = (root / "src/systems/optics/optics_system.cpp").read_text(encoding="utf-8")
    start = source.index("struct OpticsEventViewport {")
    fn = source.index("[[nodiscard]] OpticsEventViewport optics_event_viewport", start)
    block = source[start:source.index("\n}", fn) + 2]
    output = tmp_path
    program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
namespace Corona {
struct CameraDevice {
    bool viewport_rect_active, view_open;
    int view_x, view_y, view_width, view_height;
};
}
struct ImagePixelExtent { uint32_t width, height; };
BLOCK
int main() {
    auto check = [](Corona::CameraDevice camera, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        auto viewport = optics_event_viewport(camera, {1920, 1080});
        assert(viewport.x == x && viewport.y == y && viewport.width == w && viewport.height == h);
    };
    check({false, false, 24, 12, 600, 400}, 0, 0, 1920, 1080);
    check({true, false, 24, 12, 600, 400}, 24, 12, 600, 400);
    check({true, false, -5, -6, 600, 400}, 0, 0, 600, 400);
    check({true, true, 24, 12, 600, 400}, 0, 0, 1920, 1080);
    check({true, false, 24, 12, 0, 400}, 0, 0, 1920, 1080);
}
'''.replace("BLOCK", block)
    cpp = output / "test.cpp"
    exe = output / "test.exe"
    cpp.write_text(program, encoding="utf-8")
    if compiler := shutil.which("cl"):
        cmd = [compiler, "/nologo", "/std:c++20", "/utf-8", "/EHsc", str(cpp), f"/Fe{exe}"]
    else:
        cmd = [shutil.which("g++") or "g++", "-std=c++20", str(cpp), "-o", str(exe)]
    subprocess.run(cmd, cwd=output, check=True)
    subprocess.run([str(exe)], check=True, capture_output=True, text=True)
