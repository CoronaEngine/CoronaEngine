"""Game UI document validation and HTML generation.

The editor posts a UI document; this module is the only place that turns it
into the self-contained game page. Preview and save share the generator, so the
preview is the page that will ship, plus a mock bridge that is never written.
"""
from __future__ import annotations

import html
import json
import math
import re
from string import Template

import ui_catalog as catalog

SCHEMA = catalog.SCHEMA
VISIBLE_WHEN = tuple(catalog.VISIBLE_WHEN)
ACTIONS = tuple(catalog.ACTIONS)
WIDGET_TYPES = tuple(catalog.WIDGETS)
MAX_SCREENS = catalog.LIMITS["screens"]
MAX_WIDGETS_PER_SCREEN = catalog.LIMITS["perScreen"]
MAX_WIDGETS_TOTAL = catalog.LIMITS["total"]
MAX_NAME = catalog.LIMITS["name"]
MAX_DOCUMENT_BYTES = catalog.LIMITS["documentBytes"]

_ID_RE = re.compile(catalog.ID)
_COLOR_RE = re.compile(catalog.COLOR)
_SRC_RE = re.compile(catalog.IMAGE["pattern"])


class DocumentError(ValueError):
    """An invalid UI document, with the JSON-ish path of the offending field."""

    def __init__(self, path, message):
        self.path = path
        self.message = message
        super().__init__(f"{path}: {message}" if path else message)


def _fail(path, message):
    raise DocumentError(path, message)


def _join(path, key):
    return f"{path}.{key}" if path else key


def _index(path, index):
    return f"{path}[{index}]"


def _is_number(value):
    return (
        isinstance(value, (int, float))
        and not isinstance(value, bool)
        and math.isfinite(value)
    )


def _check_object(value, path):
    if not isinstance(value, dict):
        _fail(path, "expected an object")


def _check_keys(value, required, optional, path):
    for key in required:
        if key not in value:
            _fail(_join(path, key), "missing required field")
    allowed = set(required) | set(optional)
    for key in value:
        if key not in allowed:
            _fail(_join(path, key), "unknown field")


def _check_string(value, path, limit, *, allow_empty=True):
    if not isinstance(value, str):
        _fail(path, "expected a string")
    if not allow_empty and not value:
        _fail(path, "must not be empty")
    if len(value) > limit:
        _fail(path, f"longer than {limit} characters")


def _check_color(value, path):
    if not isinstance(value, str) or _COLOR_RE.fullmatch(value) is None:
        _fail(path, "expected #rgb, #rrggbb, #rrggbbaa, or transparent")


def _check_range(value, path, low, high):
    if not _is_number(value):
        _fail(path, "expected a finite number")
    if value < low or value > high:
        _fail(path, f"must be within {low}..{high}")


def _check_id(value, path):
    if not isinstance(value, str) or _ID_RE.fullmatch(value) is None:
        _fail(path, "expected 1..64 characters from [A-Za-z0-9_-]")


def _check_rect(value, path):
    _check_object(value, path)
    _check_keys(value, catalog.RECT, (), path)
    for key, bounds in catalog.RECT.items():
        _check_range(value[key], _join(path, key), *bounds)
        if key in catalog.POSITIVE_DIMENSIONS and value[key] <= 0:
            _fail(_join(path, key), "must be greater than 0")


def _check_style(defaults, style, path):
    _check_object(style, path)
    _check_keys(style, defaults, (), path)
    for key in defaults:
        spec = catalog.STYLES[key]
        field = _join(path, key)
        value = style[key]
        if spec["kind"] == "color":
            _check_color(value, field)
        elif spec["kind"] == "number":
            _check_range(value, field, spec["min"], spec["max"])
        elif isinstance(value, bool) or value not in spec["options"]:
            _fail(field, "expected one of " + ", ".join(map(str, spec["options"])))


def _check_src(value, path):
    if not isinstance(value, str):
        _fail(path, "expected a string")
    if value == "":
        return
    if "\\" in value or value.startswith("/") or ":" in value or "//" in value:
        _fail(path, "expected a project-relative path")
    if _SRC_RE.fullmatch(value) is None:
        _fail(path, "contains characters outside [A-Za-z0-9._/-]")
    parts = value.split("/")
    if len(parts) < 2 or parts[0] not in catalog.IMAGE["roots"]:
        _fail(path, "must start with assets/ or ui/")
    if any(part in ("", ".", "..") for part in parts):
        _fail(path, "path segments may not be empty, '.', or '..'")
    stem, dot, extension = parts[-1].rpartition(".")
    if not stem or not dot or extension.lower() not in catalog.IMAGE["extensions"]:
        _fail(path, "expected a png/jpg/jpeg/webp/gif/svg file")


def _check_widget(widget, path, seen_ids):
    _check_object(widget, path)
    widget_type = widget.get("type")
    if not isinstance(widget_type, str) or widget_type not in WIDGET_TYPES:
        _fail(_join(path, "type"), f"expected one of {', '.join(WIDGET_TYPES)}")
    spec = catalog.WIDGETS[widget_type]
    _check_keys(widget, ("id", *spec["defaults"]), spec["optional"], path)
    _check_id(widget["id"], _join(path, "id"))
    if widget["id"] in seen_ids:
        _fail(_join(path, "id"), "duplicate id")
    seen_ids.add(widget["id"])
    _check_string(widget["name"], _join(path, "name"), MAX_NAME)
    _check_rect(widget["rect"], _join(path, "rect"))
    _check_style(spec["defaults"]["style"], widget["style"], _join(path, "style"))
    for key in ("text", "bindSlot"):
        if key in widget:
            _check_string(widget[key], _join(path, key), catalog.LIMITS[key])
    if "src" in widget:
        _check_src(widget["src"], _join(path, "src"))
    if "action" in widget and widget["action"] not in ACTIONS:
        _fail(_join(path, "action"), f"expected one of {', '.join(ACTIONS)}")


def validate_document(document):
    """Validate the document shape; raise DocumentError at the first bad field."""
    path = ""
    _check_object(document, path)
    _check_keys(document, ("format", "resolution", "screens"), (), path)
    if document["format"] != SCHEMA:
        _fail("format", f"expected {SCHEMA}")

    resolution = document["resolution"]
    _check_object(resolution, "resolution")
    _check_keys(resolution, ("width", "height"), (), "resolution")
    for key in ("width", "height"):
        value = resolution[key]
        if not isinstance(value, int) or isinstance(value, bool):
            _fail(_join("resolution", key), "expected an integer")
        _check_range(value, _join("resolution", key), *catalog.LIMITS["resolution"])

    screens = document["screens"]
    if not isinstance(screens, list) or len(screens) < 1 or len(screens) > MAX_SCREENS:
        _fail("screens", f"expected 1..{MAX_SCREENS} screens")

    seen_ids = set()
    total_widgets = 0
    for screen_index, screen in enumerate(screens):
        screen_path = _index("screens", screen_index)
        _check_object(screen, screen_path)
        _check_keys(screen, ("id", "name", "visibleWhen", "widgets"), (), screen_path)
        _check_id(screen["id"], _join(screen_path, "id"))
        if screen["id"] in seen_ids:
            _fail(_join(screen_path, "id"), "duplicate id")
        seen_ids.add(screen["id"])
        _check_string(screen["name"], _join(screen_path, "name"), MAX_NAME)
        if screen["visibleWhen"] not in VISIBLE_WHEN:
            _fail(_join(screen_path, "visibleWhen"),
                  f"expected one of {', '.join(VISIBLE_WHEN)}")
        widgets = screen["widgets"]
        widgets_path = _join(screen_path, "widgets")
        if not isinstance(widgets, list) or len(widgets) > MAX_WIDGETS_PER_SCREEN:
            _fail(widgets_path, f"expected at most {MAX_WIDGETS_PER_SCREEN} widgets")
        for widget_index, widget in enumerate(widgets):
            total_widgets += 1
            _check_widget(widget, _index(widgets_path, widget_index), seen_ids)

    if total_widgets > MAX_WIDGETS_TOTAL:
        _fail("widgets", f"expected at most {MAX_WIDGETS_TOTAL} widgets in total")

    try:
        size = len(json.dumps(document, ensure_ascii=False, allow_nan=False).encode("utf-8"))
    except (TypeError, ValueError):
        _fail("", "document is not valid JSON")
    if size > MAX_DOCUMENT_BYTES:
        _fail("", "document is larger than 2 MiB")


# ---------------------------------------------------------------------------
# HTML generation
# ---------------------------------------------------------------------------

def _number(value):
    if isinstance(value, int):
        return str(value)
    if float(value).is_integer():
        return str(int(value))
    return repr(float(value))


def _px(value):
    return f"{_number(value)}px"


def _text(value):
    return html.escape(str(value), quote=True)


def _stage_rect(rect):
    return (
        f"left:{_px(rect['x'])};top:{_px(rect['y'])};"
        f"width:{_px(rect['w'])};height:{_px(rect['h'])};"
    )


def _image_source(src):
    if not src:
        return ""
    if src.startswith("ui/"):
        return src[len("ui/"):]
    return "../" + src


def _widget_html(widget):
    kind = widget["type"]
    inline = _stage_rect(widget["rect"])
    style = widget["style"]
    for key in catalog.WIDGETS[kind]["defaults"]["style"]:
        spec = catalog.STYLES[key]
        value = style[key]
        if _is_number(value):
            value = _number(value)
        inline += f"{spec['css']}:{value}{spec.get('unit', '')};"
    if kind == "box":
        inline += "border-style:solid;"
        return f'<div class="corona-widget corona-box" style="{inline}"></div>'
    if kind == "text":
        slot = widget.get("bindSlot")
        slot_attr = f' data-slot="{_text(slot)}"' if slot else ""
        return (
            f'<div class="corona-widget corona-text"{slot_attr} style="{inline}">'
            f"{_text(widget['text'])}</div>"
        )
    if kind == "image":
        src = _image_source(widget["src"])
        if src == "":
            return ""
        return (
            f'<img class="corona-widget corona-image" src="{_text(src)}" alt="" '
            f'draggable="false" style="{inline}">'
        )
    action = widget["action"]
    action_attr = f' data-action="{_text(action)}"' if action != "none" else ""
    return (
        f'<button type="button" class="corona-widget corona-button"{action_attr} '
        f'style="{inline}">{_text(widget["text"])}</button>'
    )


def _script_json(value):
    text = json.dumps(value, ensure_ascii=False, allow_nan=False)
    return text.replace("</", "<\\/").replace("<!--", "<\\!--")


def _default_slots(document):
    slots = {}
    for screen in document["screens"]:
        for widget in screen["widgets"]:
            if widget["type"] == "text" and widget.get("bindSlot"):
                slots.setdefault(widget["bindSlot"], widget["text"])
    return slots


_BASE_CSS = """
html, body {
  margin: 0;
  width: 100%;
  height: 100%;
  background: transparent;
  overflow: hidden;
}
body {
  position: relative;
  font-family: "Segoe UI", "Microsoft YaHei", sans-serif;
  color: #f2f5f8;
  user-select: none;
  -webkit-user-select: none;
}
#stage {
  position: absolute;
  left: 0;
  top: 0;
  transform-origin: 0 0;
}
.corona-screen {
  position: absolute;
  left: 0;
  top: 0;
  width: 100%;
  height: 100%;
  display: none;
}
.corona-screen[data-when="always"] { display: block; }
.corona-widget { position: absolute; box-sizing: border-box; margin: 0; }
.corona-text { white-space: pre-wrap; overflow: hidden; word-break: break-word; }
.corona-image { display: block; }
.corona-button {
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 0 12px;
  overflow: hidden;
  border: 0;
  font-family: inherit;
  line-height: 1.2;
  cursor: pointer;
}
"""

_RUNTIME_JS = """
(function () {
  "use strict";
  var WIDTH = $width;
  var HEIGHT = $height;
  var stage = document.getElementById("stage");
  var bridgeWarned = false;
  var literalSlots = new Map();
  var initialSlots = document.querySelectorAll("[data-slot]");
  for (var initialSlotIndex = 0; initialSlotIndex < initialSlots.length; initialSlotIndex += 1) {
    var initialSlot = initialSlots[initialSlotIndex];
    literalSlots.set(initialSlot, initialSlot.textContent);
  }

  function fit() {
    if (!stage) return;
    var scale = Math.min(window.innerWidth / WIDTH, window.innerHeight / HEIGHT);
    var left = (window.innerWidth - WIDTH * scale) / 2;
    var top = (window.innerHeight - HEIGHT * scale) / 2;
    stage.style.transform = "translate(" + left + "px," + top + "px) scale(" + scale + ")";
  }
  window.addEventListener("resize", fit);
  fit();

  var socket = null;
  var pending = new Map();
  var sequence = 0;

  function disconnect(ws, error) {
    if (socket !== ws) return;
    socket = null;
    pending.forEach(function (item) {
      clearTimeout(item.timer);
      item.reject(error);
    });
    pending.clear();
    ws.close();
  }

  function connect(endpoint) {
    var parts = endpoint.split(":");
    var ws = new WebSocket("ws://127.0.0.1:" + Number(parts[0]));
    socket = ws;
    ws.onopen = function () {
      if (socket !== ws) return;
      ws.send(parts[1]);
      pending.forEach(function (item) { ws.send(item.frame); });
    };
    ws.onclose = ws.onerror = function () {
      disconnect(ws, new Error("Game RPC connection closed"));
    };
    ws.onmessage = function (event) {
      if (socket !== ws) return;
      var reply;
      try {
        reply = JSON.parse(event.data);
      } catch (error) {
        disconnect(ws, new Error("Could not parse game RPC reply"));
        return;
      }
      var item = pending.get(reply.id);
      if (!item) return;
      pending.delete(reply.id);
      clearTimeout(item.timer);
      if (reply.error) item.reject(new Error(reply.error.message));
      else item.resolve(reply.result);
    };
  }

  function request(name, payload) {
    if (window.__previewRequest) return window.__previewRequest(name, payload || {});
    return new Promise(function (resolve, reject) {
      if (!socket) {
        var endpoint = window.coronaNative && window.coronaNative.__rpcEndpoint();
        if (!endpoint) return reject(new Error("Game runtime is starting"));
        connect(endpoint);
      }
      var id = ++sequence;
      var frame = JSON.stringify({ jsonrpc: "2.0", id: id, method: name, params: payload || {} });
      var timer = setTimeout(function () {
        pending.delete(id);
        reject(new Error(name + " timed out"));
      }, 30000);
      pending.set(id, { resolve: resolve, reject: reject, timer: timer, frame: frame });
      if (socket.readyState === 1) socket.send(frame);
    });
  }

  function visible(when, info) {
    var state = info.state;
    if (when === "always") return true;
    if (when === "playing") return state === "playing" && info.ui !== true;
    if (when === "menu") return state === "playing" && info.ui === true;
    if (when === "finished") return state === "won" || state === "lost";
    if (when === "won") return state === "won";
    if (when === "lost") return state === "lost";
    return false;
  }

  function apply(info) {
    info = info || {};
    var screens = document.querySelectorAll(".corona-screen");
    for (var index = 0; index < screens.length; index += 1) {
      var screen = screens[index];
      var when = screen.getAttribute("data-when");
      screen.style.display = visible(when, info) ? "block" : "none";
    }
    var slots = {};
    var hud = info.hud || [];
    for (var slotIndex = 0; slotIndex < hud.length; slotIndex += 1) {
      var item = hud[slotIndex];
      if (item && typeof item.slot === "string") {
        slots[item.slot] = item.text == null ? "" : String(item.text);
      }
    }
    var nodes = document.querySelectorAll("[data-slot]");
    for (var nodeIndex = 0; nodeIndex < nodes.length; nodeIndex += 1) {
      var node = nodes[nodeIndex];
      var slot = node.getAttribute("data-slot");
      if (Object.prototype.hasOwnProperty.call(slots, slot)) {
        node.textContent = slots[slot];
      } else if (literalSlots.has(node)) {
        node.textContent = literalSlots.get(node);
      }
    }
  }

  var refreshing = false;
  function refresh() {
    if (refreshing) return;
    if (!window.__previewRequest && !(window.coronaNative && window.coronaNative.__rpcEndpoint)) {
      if (!bridgeWarned) {
        bridgeWarned = true;
        console.warn("[corona-ui] coronaNative is unavailable; showing literal content only");
      }
      return;
    }
    if (!window.__previewRequest && !socket && !window.coronaNative.__rpcEndpoint()) return;
    refreshing = true;
    request("game.info").then(apply).catch(function (error) {
      console.warn("[corona-ui] game.info failed", error);
    }).finally(function () { refreshing = false; });
  }
  setInterval(refresh, 250);
  refresh();

  function perform(action) {
    if (action === "menu.close") return request("game.menu", { open: false });
    if (action === "save") return request("game.save", {});
    if (action === "load") return request("game.load", {});
    if (action === "restart") return request("game.restart", {});
    if (action === "quit") return request("game.quit", {});
    return Promise.resolve();
  }

  var buttons = document.querySelectorAll("[data-action]");
  for (var buttonIndex = 0; buttonIndex < buttons.length; buttonIndex += 1) {
    (function (button) {
      button.addEventListener("click", function () {
        var action = button.getAttribute("data-action");
        perform(action).catch(function (error) {
          console.warn("[corona-ui] action failed", action, error);
        });
      });
    })(buttons[buttonIndex]);
  }
})();
"""

_PREVIEW_MOCK_JS = """
(function () {
  "use strict";
  var info = $info;

  function notify() {
    if (window.parent && window.parent !== window) {
      try {
        window.parent.postMessage({
          type: "corona-ui-preview-info",
          ui: info.ui === true,
          state: info.state
        }, "*");
      } catch (error) {
        // A detached preview iframe has no parent to notify.
      }
    }
  }

  window.__previewRequest = async function (name, data) {
    if (name === "game.info") return info;
    var result = {};
    if (name === "game.menu") {
      info.ui = data.open === undefined ? true : !!data.open;
      info.paused = info.ui;
    } else if (name === "game.save") {
      result = { saved: true };
    } else if (name === "game.load") {
      result = { loaded: true, state: info.state };
    } else if (name === "game.restart") {
      info.ui = false;
      info.paused = false;
      info.state = "playing";
      result = info;
    } else if (name === "game.quit") {
      result = {};
    }
    notify();
    return result;
  };

  window.addEventListener("message", function (event) {
    var data = event.data || {};
    if (!data || data.type !== "corona-ui-preview") return;
    if (typeof data.ui === "boolean") {
      info.ui = data.ui;
      info.paused = data.ui;
    }
    if (data.state === "playing" || data.state === "won" || data.state === "lost") {
      info.state = data.state;
    }
    if (data.hud && typeof data.hud === "object") {
      var list = [];
      for (var slot in data.hud) {
        if (Object.prototype.hasOwnProperty.call(data.hud, slot)) {
          list.push({ slot: slot, text: String(data.hud[slot]) });
        }
      }
      info.hud = list;
    }
  });
})();
"""

_PAGE = Template("""<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<!-- Generated by CoronaEngine UI editor from ui/ui.json. Do not edit by hand. -->
<title>Corona UI</title>
$preview_head<style>$css</style>
</head>
<body>
<div id="stage" style="width:${width}px;height:${height}px">
$body
</div>
$preview_mock<script>
$runtime
</script>
</body>
</html>
""")


def compile_document(document, *, preview=False, base_url=None):
    """Validate and render one self-contained game UI page."""
    validate_document(document)
    if not isinstance(preview, bool):
        raise DocumentError("preview", "expected a boolean")
    if preview and base_url is not None and not isinstance(base_url, str):
        raise DocumentError("base_url", "expected a string")

    width = document["resolution"]["width"]
    height = document["resolution"]["height"]
    screens = []
    for screen in document["screens"]:
        widgets = "".join(_widget_html(widget) for widget in screen["widgets"])
        screens.append(
            f'<section class="corona-screen" data-when="{screen["visibleWhen"]}">'
            f"{widgets}</section>"
        )

    preview_head = ""
    if preview and base_url:
        preview_head = f'<base href="{_text(base_url)}">\n'
    preview_mock = ""
    if preview:
        initial = {
            "project": "preview",
            "scene": 0,
            "modules": 0,
            "error": None,
            "ui": False,
            "paused": False,
            "state": "playing",
            "prompt": None,
            "hud": [
                {"slot": slot, "text": text}
                for slot, text in _default_slots(document).items()
            ],
            "player": None,
            "view": None,
        }
        mock_script = Template(_PREVIEW_MOCK_JS).substitute(info=_script_json(initial))
        preview_mock = (
            f'<script id="corona-ui-preview-mock">\n{mock_script}\n</script>\n'
        )

    runtime = Template(_RUNTIME_JS).substitute(
        width=width,
        height=height,
    )
    return _PAGE.substitute(
        preview_head=preview_head,
        css=_BASE_CSS,
        width=width,
        height=height,
        body="\n".join(screens),
        preview_mock=preview_mock,
        runtime=runtime,
    )
