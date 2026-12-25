"""The HTML view, popup and DAG upload preserve premultiplied BGRA bytes."""

from pathlib import Path

SRC = Path(__file__).resolve().parents[3] / "src"


def test_browser_texture_declares_exactly_one_channel_order():
    display = (SRC / "systems/display/display_system.cpp").read_text(encoding="utf-8")
    upload = display.split("void DisplaySystem::upload_cpu_frame(", 1)[1].split("\n}", 1)[0]
    assert "HardwareImage::Format::RGBA8_UNORM" in upload
    assert "texture.copyFrom(frame.bgra.data())" in upload
    shader = (SRC / "systems/display/shaders/composite.comp.glsl").read_text(encoding="utf-8")
    assert "srgbToLinear(sampleValue.bgr / sampleValue.a) * sampleValue.a" in shader


def test_no_host_swizzle():
    cef = SRC / "host/html/cef"
    assert "std::swap(pixels[i], pixels[i + 2]);" not in (cef / "cef_client.cpp").read_text(encoding="utf-8")
    assert "pixels_[i * kChannels + 0] = src[i * kChannels + 2];" not in (
        cef / "popup_overlay.cpp"
    ).read_text(encoding="utf-8")


if __name__ == "__main__":
    test_browser_texture_declares_exactly_one_channel_order()
    test_no_host_swizzle()
