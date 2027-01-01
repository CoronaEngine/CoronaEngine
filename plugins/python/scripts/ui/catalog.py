"""UI definitions consumed by the inspector, MCP edits and page compiler."""
from copy import deepcopy
import json
from uuid import uuid4

from shared.interface_registry import InterfaceRegistry

SCHEMA = "corona.ui/1"
VISIBLE_WHEN = {"always": "始终显示", "playing": "游玩中", "menu": "暂停菜单",
                "finished": "结算", "won": "胜利", "lost": "失败"}
ACTIONS = {"none": "无", "menu.close": "关闭菜单", "save": "保存",
           "load": "读取", "restart": "重开", "quit": "退出"}
LIMITS = dict(screens=16, perScreen=200, total=1000, name=128, text=2000, bindSlot=128,
              documentBytes=2 * 1024 * 1024, resolution=[320, 8192])
RECT = {"x": [-16384, 16384], "y": [-16384, 16384], "w": [0, 8192], "h": [0, 8192]}
POSITIVE_DIMENSIONS = ["w", "h"]
IMAGE = dict(roots=["assets", "ui"], extensions=["png", "jpg", "jpeg", "webp", "gif", "svg"],
             pattern=r"^[A-Za-z0-9._/-]+$")
COLOR = r"^(#[0-9a-fA-F]{3}|#[0-9a-fA-F]{6}|#[0-9a-fA-F]{8}|transparent)$"
ID = r"^[A-Za-z0-9_-]{1,64}$"
STYLES = {
    "background": dict(kind="color", label="背景", css="background"),
    "borderColor": dict(kind="color", label="边框", css="border-color"),
    "color": dict(kind="color", label="文字颜色", css="color"),
    "borderWidth": dict(kind="number", label="边框宽", min=0, max=64, step=1, css="border-width", unit="px"),
    "borderRadius": dict(kind="number", label="圆角", min=0, max=4096, step=1, css="border-radius", unit="px"),
    "opacity": dict(kind="number", label="不透明度", min=0, max=1, step=0.01, css="opacity"),
    "fontSize": dict(kind="number", label="字号", min=6, max=512, step=1, css="font-size", unit="px"),
    "fontWeight": dict(kind="select", label="粗细", options=[400, 600, 700], css="font-weight"),
    "textAlign": dict(kind="select", label="对齐", options=["left", "center", "right"], css="text-align"),
    "fit": dict(kind="select", label="填充", options=["contain", "cover", "fill"], css="object-fit"),
}
FIELDS = {"text": "文字", "bindSlot": "槽位", "src": "路径", "action": "动作"}
DEFAULT_SCREEN = dict(name="HUD", visibleWhen="always")
RESOLUTION = dict(width=1920, height=1080)


def _widget(kind, label, width, height, style, optional=(), **fields):
    defaults = dict(type=kind, name=label, rect=dict(x=0, y=0, w=width, h=height), style=style, **fields)
    return kind, None, dict(defaults=defaults, optional=list(optional))


# All UI components are Python extensions. No running engine is needed to export pages.
WIDGETS = InterfaceRegistry(None).project("ui", [
    _widget("box", "面板", 320, 180, dict(background="#0a0e12", borderColor="#ffffff",
                                        borderWidth=1, borderRadius=8, opacity=0.72)),
    _widget("text", "文本", 320, 48, dict(color="#f2f5f8", fontSize=24, fontWeight=400, textAlign="left"),
            optional=("bindSlot",), text="文本"),
    _widget("image", "图片", 160, 160, dict(fit="contain", opacity=1), src=""),
    _widget("button", "按钮", 200, 56, dict(background="#7dd3fc", color="#0b1116", fontSize=24,
                                         fontWeight=600, borderRadius=8), text="按钮", action="none"),
])


def describe():
    return deepcopy(dict(format=SCHEMA, widgets=WIDGETS, styles=STYLES, fields=FIELDS,
                         actions=ACTIONS, visibleWhen=VISIBLE_WHEN, limits=LIMITS, rect=RECT,
                         positiveDimensions=POSITIVE_DIMENSIONS, image=IMAGE, colorPattern=COLOR,
                         idPattern=ID, resolution=RESOLUTION, screen=DEFAULT_SCREEN))


def default_document():
    return dict(format=SCHEMA, resolution=RESOLUTION.copy(),
                screens=[dict(DEFAULT_SCREEN, id="s-" + uuid4().hex, widgets=[])])


def create_widget(kind):
    return dict(deepcopy(WIDGETS[kind]["defaults"]), id="w-" + uuid4().hex)


if __name__ == "__main__":
    print(json.dumps(describe()))
