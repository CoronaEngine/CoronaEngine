"""The UI document validator and generator.

The generator owns the only game-facing HTML; the tests pin its shape, escaping,
preview-only additions, and the validation paths the editor relies on.
"""
import math
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

import ui_codegen  # noqa: E402


def _document():
    return {
        "format": "corona.ui/1",
        "resolution": {"width": 1920, "height": 1080},
        "screens": [{
            "id": "s-hud",
            "name": "HUD",
            "visibleWhen": "always",
            "widgets": [
                {
                    "id": "w-box1", "type": "box", "name": "底板",
                    "rect": {"x": 24, "y": 24, "w": 520, "h": 168},
                    "style": {"background": "#0a0e12", "borderColor": "#ffffff",
                              "borderWidth": 1, "borderRadius": 8, "opacity": 0.72},
                },
                {
                    "id": "w-text1", "type": "text", "name": "目标",
                    "rect": {"x": 44, "y": 44, "w": 480, "h": 40},
                    "style": {"color": "#f2f5f8", "fontSize": 24,
                              "fontWeight": 600, "textAlign": "left"},
                    "text": "目标：寻找长老狼",
                    "bindSlot": "目标",
                },
                {
                    "id": "w-img1", "type": "image", "name": "图标",
                    "rect": {"x": 560, "y": 24, "w": 96, "h": 96},
                    "style": {"fit": "contain", "opacity": 1},
                    "src": "assets/ui/icon.png",
                },
                {
                    "id": "w-btn1", "type": "button", "name": "继续",
                    "rect": {"x": 860, "y": 600, "w": 200, "h": 56},
                    "style": {"background": "#7dd3fc", "color": "#0b1116",
                              "fontSize": 24, "fontWeight": 600, "borderRadius": 8},
                    "text": "继续",
                    "action": "menu.close",
                },
                {
                    "id": "w-btn2", "type": "button", "name": "重开",
                    "rect": {"x": 1072, "y": 600, "w": 200, "h": 56},
                    "style": {"background": "#7dd3fc", "color": "#0b1116",
                              "fontSize": 24, "fontWeight": 600, "borderRadius": 8},
                    "text": "重开",
                    "action": "restart",
                },
            ],
        }],
    }


def test_validate_accepts_the_reference_document():
    assert ui_codegen.validate_document(_document()) is None


def test_compile_renders_screens_widgets_and_bindings():
    html = ui_codegen.compile_document(_document())
    assert html.startswith("<!doctype html>")
    assert 'id="stage"' in html
    assert 'class="corona-screen" data-when="always"' in html
    assert 'data-slot="目标"' in html
    assert 'data-action="menu.close"' in html
    assert 'data-action="restart"' in html


def test_compile_escapes_text_and_script_data():
    doc = _document()
    doc["screens"][0]["widgets"][1]["text"] = "</script><b>&\"</b>"
    doc["screens"][0]["widgets"][1]["bindSlot"] = '"目标"'
    html = ui_codegen.compile_document(doc)
    assert "</script><b>" not in html
    assert "&lt;/script&gt;&lt;b&gt;&amp;&quot;&lt;/b&gt;" in html
    assert 'data-slot="&quot;目标&quot;"' in html
    preview = ui_codegen.compile_document(
        doc, preview=True, base_url="file:///D:/proj/ui/")
    assert "</script><b>" not in preview
    assert "<\\/script>" not in html


def test_compile_maps_image_sources_relative_to_the_ui_page():
    doc = _document()
    doc["screens"][0]["widgets"][2]["src"] = "assets/ui/icon.png"
    assert 'src="../assets/ui/icon.png"' in ui_codegen.compile_document(doc)
    doc["screens"][0]["widgets"][2]["src"] = "ui/bg.png"
    assert 'src="bg.png"' in ui_codegen.compile_document(doc)
    doc["screens"][0]["widgets"][2]["src"] = ""
    assert "<img" not in ui_codegen.compile_document(doc)


def test_preview_adds_base_and_mock_only_in_preview():
    game = ui_codegen.compile_document(_document())
    preview = ui_codegen.compile_document(
        _document(), preview=True, base_url="file:///D:/proj/ui/")
    assert "corona-ui-preview-mock" not in game
    assert "<base" not in game
    assert 'id="corona-ui-preview-mock"' in preview
    assert '<base href="file:///D:/proj/ui/">' in preview
    assert "corona-ui-preview" in preview
    assert "corona-ui-preview-info" in preview
    assert '"hud"' in preview


def test_preview_mock_uses_literal_slot_texts():
    doc = _document()
    doc["screens"][0]["widgets"][1]["text"] = "示例文本"
    preview = ui_codegen.compile_document(
        doc, preview=True, base_url="file:///D:/proj/ui/")
    assert "示例文本" in preview


def test_compile_emits_every_screen_condition():
    doc = _document()
    doc["screens"] = [
        {"id": f"s-{index}", "name": name, "visibleWhen": name, "widgets": []}
        for index, name in enumerate(("always", "playing", "menu", "finished", "won", "lost"))
    ]
    html = ui_codegen.compile_document(doc)
    for name in ("always", "playing", "menu", "finished", "won", "lost"):
        assert f'data-when="{name}"' in html


@pytest.mark.parametrize("mutate, path", [
    (lambda d: d.update({"format": "other"}), "format"),
    (lambda d: d["screens"][0]["widgets"][0].update({"extra": 1}),
     "screens[0].widgets[0].extra"),
    (lambda d: d["screens"][0]["widgets"][1]["style"].update({"fontWeight": 500}),
     "screens[0].widgets[1].style.fontWeight"),
    (lambda d: d["screens"][0]["widgets"][0]["style"].update({"background": "url(x)"}),
     "screens[0].widgets[0].style.background"),
    (lambda d: d["screens"][0]["widgets"][2].update({"src": "assets/../x.png"}),
     "screens[0].widgets[2].src"),
    (lambda d: d["screens"][0]["widgets"][2].update({"src": "https://x/y.png"}),
     "screens[0].widgets[2].src"),
    (lambda d: d["screens"][0]["widgets"][3].update({"action": "menu.open"}),
     "screens[0].widgets[3].action"),
    (lambda d: d["screens"][0]["widgets"][1].update(
        {"id": d["screens"][0]["widgets"][0]["id"]}), "screens[0].widgets[1].id"),
])
def test_validation_rejects_invalid_documents(mutate, path):
    doc = _document()
    mutate(doc)
    with pytest.raises(ui_codegen.DocumentError) as error:
        ui_codegen.compile_document(doc)
    assert error.value.path == path


@pytest.mark.parametrize("mutate, path", [
    (lambda d: d["resolution"].update({"width": 319}), "resolution.width"),
    (lambda d: d["resolution"].update({"height": 8193}), "resolution.height"),
    (lambda d: d.update({"screens": []}), "screens"),
    (lambda d: d["screens"][0].update({"visibleWhen": "paused"}),
     "screens[0].visibleWhen"),
    (lambda d: d["screens"][0]["widgets"][0].update({"type": "panel"}),
     "screens[0].widgets[0].type"),
    (lambda d: d["screens"][0]["widgets"][0]["style"].update({"opacity": 1.1}),
     "screens[0].widgets[0].style.opacity"),
    (lambda d: d["screens"][0]["widgets"][0]["style"].update({"opacity": True}),
     "screens[0].widgets[0].style.opacity"),
    (lambda d: d["screens"][0]["widgets"][0]["rect"].update({"x": True}),
     "screens[0].widgets[0].rect.x"),
    (lambda d: d["screens"][0]["widgets"][0]["rect"].update({"w": 0}),
     "screens[0].widgets[0].rect.w"),
    (lambda d: d["screens"][0]["widgets"][0]["rect"].update({"x": math.inf}),
     "screens[0].widgets[0].rect.x"),
    (lambda d: d["screens"][0]["widgets"][2].update({"src": "assets/ui/file.exe"}),
     "screens[0].widgets[2].src"),
    (lambda d: d["screens"][0]["widgets"][1].update({"bindSlot": "x" * 129}),
     "screens[0].widgets[1].bindSlot"),
    (lambda d: d["screens"][0]["widgets"][1].pop("text"),
     "screens[0].widgets[1].text"),
    (lambda d: d["screens"][0]["widgets"][0]["style"].pop("background"),
     "screens[0].widgets[0].style.background"),
    (lambda d: d["screens"][0]["widgets"][2].update({"src": "ui/a b.png"}),
     "screens[0].widgets[2].src"),
    (lambda d: d["screens"][0]["widgets"][0]["style"].update(
        {"background": "#ffffff\n"}), "screens[0].widgets[0].style.background"),
    (lambda d: d["screens"][0]["widgets"][0].update({"id": "w-box1\n"}),
     "screens[0].widgets[0].id"),
    (lambda d: d["screens"][0]["widgets"][2].update(
        {"src": "assets/ui/icon.png/"}), "screens[0].widgets[2].src"),
    (lambda d: d["screens"][0]["widgets"][2].update(
        {"src": "assets/ui/icon.png\n"}), "screens[0].widgets[2].src"),
])
def test_validation_rejects_out_of_contract_values(mutate, path):
    doc = _document()
    mutate(doc)
    with pytest.raises(ui_codegen.DocumentError) as error:
        ui_codegen.validate_document(doc)
    assert error.value.path == path


def _box(index, screen_index=0):
    return {
        "id": f"w-box-{screen_index}-{index}", "type": "box", "name": "box",
        "rect": {"x": 0, "y": 0, "w": 10, "h": 10},
        "style": {"background": "#000000", "borderColor": "#000000",
                  "borderWidth": 0, "borderRadius": 0, "opacity": 1},
    }


def test_screen_and_widget_limits_are_rejected():
    doc = _document()
    doc["screens"][0]["widgets"] = [_box(index) for index in range(201)]
    with pytest.raises(ui_codegen.DocumentError) as error:
        ui_codegen.compile_document(doc)
    assert error.value.path == "screens[0].widgets"

    doc = _document()
    doc["screens"] = [{"id": f"s-{i}", "name": "x", "visibleWhen": "always",
                       "widgets": []} for i in range(17)]
    with pytest.raises(ui_codegen.DocumentError) as error:
        ui_codegen.compile_document(doc)
    assert error.value.path == "screens"

    doc = _document()
    doc["screens"] = [
        {"id": f"s-{i}", "name": "x", "visibleWhen": "always",
         "widgets": [_box(j, i) for j in range(200)]}
        for i in range(6)
    ]
    with pytest.raises(ui_codegen.DocumentError) as error:
        ui_codegen.compile_document(doc)
    assert error.value.path == "widgets"


def test_unknown_top_level_field_and_missing_document_are_rejected():
    doc = _document()
    doc["generated"] = {"file": "index.html", "sha256": "0" * 64}
    with pytest.raises(ui_codegen.DocumentError) as error:
        ui_codegen.compile_document(doc)
    assert error.value.path == "generated"
    with pytest.raises(ui_codegen.DocumentError):
        ui_codegen.compile_document(None)


def test_color_transparent_is_allowed():
    doc = _document()
    doc["screens"][0]["widgets"][0]["style"]["background"] = "transparent"
    assert ui_codegen.validate_document(doc) is None
