"""The HTML view, popup overlay and UI upload must preserve BGRA byte order."""

import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
HOST_ROOT = REPO_ROOT / "src" / "host"
VIEW_SOURCE = HOST_ROOT / "html" / "cef" / "cef_client.cpp"
POPUP_SOURCE = HOST_ROOT / "html" / "cef" / "popup_overlay.cpp"
TEXTURE_SOURCE = HOST_ROOT / "ui" / "vulk" / "ui_texture_registry.cpp"

# view 侧转换：PET_VIEW 分支里逐像素交换 R/B。
VIEW_CONVERSION = "std::swap(pixels[i], pixels[i + 2]);"
# popup 侧转换：按通道索引把 B/R 对调（`pixels_[i*k+0] = src[i*k+2];`）。
POPUP_CONVERSION = "pixels_[i * kChannels + 0] = src[i * kChannels + 2];"

RGBA_FORMAT = "HardwareImage::Format::RGBA8_SRGB"
BGRA_FORMAT = "HardwareImage::Format::BGRA8_SRGB"

# Only check the registry's own pixel upload, independent of native texture registration.
BROWSER_TEXTURE_MARKER = "UiTextureRegistry::upload_new("


def _read(path: Path) -> str:
    assert path.is_file(), f"缺少被检查的源文件：{path}"
    return path.read_text(encoding="utf-8")


def _browser_texture_declaration(text: str) -> str:
    """截取浏览器纹理的原生构造表达式。"""
    index = text.find(BROWSER_TEXTURE_MARKER)
    assert index != -1, f"未找到 CEF 浏览器纹理的创建点（{BROWSER_TEXTURE_MARKER}）"
    return text[index : text.index("\n}", index)]


def test_browser_texture_declares_exactly_one_channel_order():
    declaration = _browser_texture_declaration(_read(TEXTURE_SOURCE))
    declares_rgba = RGBA_FORMAT in declaration
    declares_bgra = BGRA_FORMAT in declaration
    assert declares_rgba != declares_bgra, (
        "CEF 浏览器纹理必须且只能声明一种通道序（SRGBA8_UNORM 或 SBGRA8_UNORM），"
        f"实际：SRGBA8_UNORM={declares_rgba}, SBGRA8_UNORM={declares_bgra}"
    )


def test_view_and_popup_convert_the_bitmap_in_lockstep():
    view_converts = VIEW_CONVERSION in _read(VIEW_SOURCE)
    popup_converts = POPUP_CONVERSION in _read(POPUP_SOURCE)
    assert view_converts == popup_converts, (
        "view 侧与 popup 侧的 BGRA→RGBA 转换必须同步："
        "composite_over() 会把 popup 像素直接 memcpy 到 view 缓冲，只改一边会让浮层颜色错乱"
        f"（view_converts={view_converts}, popup_converts={popup_converts}）"
    )


def test_texture_format_agrees_with_the_cpu_conversion():
    declaration = _browser_texture_declaration(_read(TEXTURE_SOURCE))
    declares_rgba = RGBA_FORMAT in declaration
    view_converts = VIEW_CONVERSION in _read(VIEW_SOURCE)
    assert declares_rgba == view_converts, (
        "纹理格式声明与 CPU 转换必须互为反操作：转换过的缓冲是 RGBA（需 SRGBA8_UNORM），"
        f"未转换的是 BGRA（需 SBGRA8_UNORM）。实际：declares_rgba={declares_rgba}, "
        f"view_converts={view_converts}"
    )


def test_html_frame_is_consumed_as_bgra():
    view = _read(VIEW_SOURCE)
    popup = _read(POPUP_SOURCE)
    # Check the direct copies, too. The absence of a particular swap loop does
    # not by itself prove that these are still the paths producing pixels.
    assert re.search(r"memcpy\(\s*(?:\w+->)?pixel_buffer\.data\(\)\s*,\s*buffer\s*,", view)
    assert re.search(r"memcpy\(\s*pixels_\.data\(\)\s*,", popup)
    assert BGRA_FORMAT in _browser_texture_declaration(_read(TEXTURE_SOURCE))
    assert VIEW_CONVERSION not in view
    assert POPUP_CONVERSION not in popup


if __name__ == "__main__":
    # 本仓环境没有 pytest，但这个棘轮必须真的被执行（否则它拦不住任何东西）：
    # 既保留 pytest 能发现的 test_* 函数，又允许 `python <file>` / ctest 直接运行。
    import sys

    failures: list[str] = []
    for name, candidate in sorted(globals().items()):
        if name.startswith("test_") and callable(candidate):
            try:
                candidate()
            except AssertionError as error:
                failures.append(f"{name}: {error}")

    for failure in failures:
        print(f"FAIL {failure}")
    print(f"{'FAILED' if failures else 'OK'}: {len(failures)} failure(s)")
    sys.exit(1 if failures else 0)
