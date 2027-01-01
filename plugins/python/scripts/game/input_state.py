"""Frame-local device state shared by all scripts in a game session."""
import math
from types import MappingProxyType

from game.input_stream import InputStream


_MODIFIERS = ("ctrl", "shift", "alt", "meta", "caps_lock", "num_lock", "scroll_lock")
_MOD_KEYS = {"ctrl": ("ControlLeft", "ControlRight"), "shift": ("ShiftLeft", "ShiftRight"),
             "alt": ("AltLeft", "AltRight"), "meta": ("MetaLeft", "MetaRight")}


class Modifiers:
    """A snapshot. The bit order is shared with the native input event."""

    def __init__(self, mask=0):
        for bit, name in enumerate(_MODIFIERS):
            setattr(self, name, bool(mask & (1 << bit)))


class Mouse:
    """Requested mouse settings and coordinates of the latest pointer sample."""

    def __init__(self, state, submit, warp):
        self._state = state
        self._submit = submit
        self._warp = warp
        self._viewport = None
        self._inside_window = False
        self._window = (0, 0, 0, 0)
        self._scale = (1, 1)
        self._mode = "absolute"
        self._visible = True
        self._confined = False
        self._cursor = "default"
        self._image = (b"", 0, 0, 0, 0)

    def _sync(self):
        if self._submit:
            self._submit(self.mode == "relative", self.visible, self.confined, self.cursor, *self._image)

    @property
    def mode(self):
        return self._mode

    @mode.setter
    def mode(self, value):
        if value not in ("absolute", "relative"):
            raise ValueError("mouse mode must be absolute or relative")
        self._mode = value
        self._sync()

    @property
    def visible(self):
        return self._visible

    @visible.setter
    def visible(self, value):
        self._visible = bool(value)
        self._sync()

    @property
    def confined(self):
        return self._confined

    @confined.setter
    def confined(self, value):
        self._confined = bool(value)
        self._sync()

    @property
    def cursor(self):
        return self._cursor

    @cursor.setter
    def cursor(self, name):
        if name not in ("default", "pointer", "text", "crosshair", "move", "wait", "resize_ew", "resize_ns"):
            raise ValueError("unsupported system cursor")
        self._cursor = name
        self._image = (b"", 0, 0, 0, 0)
        self._sync()

    def set_cursor_rgba(self, width, height, rgba, hot_x=0, hot_y=0):
        if not (all(isinstance(v, int) for v in (width, height, hot_x, hot_y))
                and 0 <= hot_x < width <= 256 and 0 <= hot_y < height <= 256
                and isinstance(rgba, (bytes, bytearray)) and len(rgba) == width * height * 4):
            raise ValueError("expected RGBA8 pixels, dimensions 1..256 and a hotspot inside the image")
        self._cursor = "custom"
        self._image = (bytes(rgba), width, height, hot_x, hot_y)
        self._sync()

    def set_position(self, x, y):
        if self.mode != "absolute" or not math.isfinite(x) or not math.isfinite(y):
            raise ValueError("warping requires absolute mode and finite coordinates")
        if self._warp:
            self._warp(x, y)

    def set_viewport(self, x, y, width, height):
        if not all(map(math.isfinite, (x, y, width, height))) or width <= 0 or height <= 0:
            raise ValueError("invalid logical viewport")
        self._viewport = (x, y, width, height)

    def reset_viewport(self):
        self._viewport = None

    @property
    def position(self):
        return self._state.mouse_position

    @property
    def delta(self):
        return self._state.mouse_delta

    @property
    def pixel_position(self):
        x, y = self.position
        return x * self._scale[0], y * self._scale[1]

    @property
    def viewport(self):
        return self._viewport or self._window

    @property
    def viewport_position(self):
        x, y = self.position
        return x - self.viewport[0], y - self.viewport[1]

    @property
    def normalized_position(self):
        x, y = self.viewport_position
        w, h = self.viewport[2:]
        return (x / w, y / h) if w > 0 and h > 0 else None

    @property
    def inside_viewport(self):
        p = self.normalized_position
        return self._inside_window and p is not None and 0 <= p[0] < 1 and 0 <= p[1] < 1



class ButtonState:
    """Keyboard codes or mouse button names, independent of game actions."""

    def __init__(self):
        self._held = set()
        self._pressed = set()
        self._released = set()

    def pressed(self, code):
        return code in self._pressed

    def held(self, code):
        return code in self._held

    def released(self, code):
        return code in self._released

    def _begin_frame(self):
        self._pressed.clear()
        self._released.clear()

    def _change(self, code, down):
        if down:
            if code not in self._held:
                self._pressed.add(code)
                self._held.add(code)
        elif code in self._held:
            self._released.add(code)
            self._held.remove(code)


class InputState(InputStream):
    """Updated in queue order. Read the complete frame in a tick handler."""

    def __init__(self, set_text_input=None, set_mouse=None, warp_mouse=None, native_stats=None):
        super().__init__(native_stats)
        self.mouse = Mouse(self, set_mouse, warp_mouse)
        self.key_repeat = False
        self.keys = ButtonState()
        self.scancodes = ButtonState()
        self.buttons = ButtonState()
        self._logical_by_scan = {}
        self._set_text_input = set_text_input
        self._text_active = False
        self._events = []
        self.reset()

    @property
    def text_active(self):
        return self._text_active

    def start_text_input(self):
        """Request UTF-8 commits from SDL, including IME-confirmed text."""
        if not self._text_active:
            if self._set_text_input:
                self._set_text_input(True)
            self._text_active = True

    def stop_text_input(self):
        if self._text_active:
            if self._set_text_input:
                self._set_text_input(False)
            self._text_active = False

    @property
    def events(self):
        """Ordered, read-only samples since the last frame or cancellation."""
        return tuple(self._events)

    @property
    def held_keys(self):
        return frozenset(self.keys._held)

    def begin_frame(self):
        self._events.clear()
        self.keys._begin_frame()
        self.scancodes._begin_frame()
        self.buttons._begin_frame()
        self.text = ""
        self.mouse_delta = (0.0, 0.0)
        self.wheel = (0.0, 0.0)
        self.cancelled = False

    def reset(self):
        self.stop_text_input()
        self.modifiers = Modifiers()
        self.mouse._inside_window = False
        self.mouse._window = (0, 0, 0, 0)
        self.mouse._scale = (1, 1)
        self.begin_frame()
        self.keys._held.clear()
        self.scancodes._held.clear()
        self._logical_by_scan.clear()
        self.buttons._held.clear()
        self.mouse_position = (0.0, 0.0)
        self.last_mouse = {"x": 0.0, "y": 0.0, "dx": 0.0, "dy": 0.0, "button": ""}

    def reset_devices(self):
        self.cancel_pending()
        self._recording = None
        self.live_enabled = True
        self.key_repeat = False
        self.mouse = Mouse(self, self.mouse._submit, self.mouse._warp)
        self.mouse._sync()

    def _snapshot_input(self):
        return dict(keys=list(self.keys._held), buttons=list(self.buttons._held),
                    scancodes=list(self.scancodes._held), layout=list(self._logical_by_scan.items()),
                    position=self.mouse_position, window=self.mouse._window, scale=self.mouse._scale,
                    inside=self.mouse._inside_window,
                    modifier_mask=sum(1 << bit for bit, name in enumerate(_MODIFIERS)
                                      if getattr(self.modifiers, name)))

    def _restore_snapshot(self, initial):
        # Held state predates frame one. Do not synthesize presses or callbacks.
        for name in ("keys", "buttons", "scancodes"):
            getattr(self, name)._held.update(initial[name])
        self._logical_by_scan.update(initial["layout"])
        self.modifiers = Modifiers(initial["modifier_mask"])
        self.mouse_position = initial["position"]
        self.last_mouse.update(x=self.mouse_position[0], y=self.mouse_position[1])
        self.mouse._window = initial["window"]
        self.mouse._scale = initial["scale"]
        self.mouse._inside_window = initial["inside"]

    def callback_payload(self):
        sample = dict(self._events[-1])
        sample["modifiers"] = dict(sample["modifiers"])
        return sample

    def _record(self, event):
        sample = dict(event)
        sample.setdefault("source", "synthetic")
        sample.setdefault("timestamp_ns", 0)
        sample.setdefault("device_id", 0)
        sample.setdefault("window_id", 0)
        sample.setdefault("repeat", False)
        sample.setdefault("clicks", 0)
        mods = event.get("modifiers")
        if isinstance(mods, dict):
            self.modifiers = Modifiers()
            for name in _MODIFIERS:
                setattr(self.modifiers, name, bool(mods.get(name)))
        elif "modifier_mask" in event:
            self.modifiers = Modifiers(event["modifier_mask"])
        elif event["kind"] in ("keyDown", "keyUp"):
            for name, codes in _MOD_KEYS.items():
                if event["code"] in codes:
                    setattr(self.modifiers, name, any(self.keys.held(code) for code in codes))
        sample["modifiers"] = MappingProxyType(vars(self.modifiers).copy())
        self._events.append(MappingProxyType(sample))

    def apply(self, event):
        """Accumulate one sample and report whether it was accepted."""
        kind = event.get("kind")
        if kind == "reset":
            self.reset()
            self.cancelled = True
            return False
        if kind == "text":
            text = event.get("text")
            if not self._text_active or not isinstance(text, str) or not text:
                return False
            self._record(event)
            self.text += text
            return True
        if kind in ("keyDown", "keyUp"):
            code = event.get("code")
            if not code:
                return False
            if kind == "keyDown" and event.get("repeat"):
                if self.key_repeat:
                    self._record(event)
                return False
            down = kind == "keyDown"
            scan = event.get("scancode")
            scan_id = event.get("scancode_id")
            if scan:
                self.scancodes._change(scan, down)
            if scan_id:
                self.scancodes._change(scan_id, down)
            physical = scan_id or scan
            if physical:
                # Match releases to the original layout even if it changed
                # while a key was held. Two physical keys may map to one code.
                if down:
                    code = self._logical_by_scan.setdefault(physical, code)
                else:
                    code = self._logical_by_scan.pop(physical, code)
                    if code in self._logical_by_scan.values():
                        self._record(event)
                        return True
            self.keys._change(str(code), down)
            self._record(event)
            return True
        if kind not in ("mouse", "pointerState"):
            return False
        if event.get("viewport_width", 0) > 0 and event.get("viewport_height", 0) > 0:
            self.mouse._window = (event.get("viewport_x", 0), event.get("viewport_y", 0),
                                  event["viewport_width"], event["viewport_height"])
            self.mouse._scale = (event.get("scale_x", 1), event.get("scale_y", 1))
        self.mouse._inside_window = event.get("event") != "leave"
        if kind == "pointerState":
            if "modifier_mask" in event:
                self.modifiers = Modifiers(event["modifier_mask"])
            if self.mouse._inside_window:
                self.mouse_position = (event["x"], event["y"])
            return False
        action = event.get("event")
        if action not in ("move", "down", "up", "wheel"):
            return False
        self._record(event)
        dx = float(event.get("dx") or 0.0)
        dy = float(event.get("dy") or 0.0)
        if action == "wheel":
            self.mouse_position = (event.get("x", self.mouse_position[0]), event.get("y", self.mouse_position[1]))
            self.wheel = (self.wheel[0] + dx, self.wheel[1] + dy)
            return True
        x = float(event.get("x", self.mouse_position[0]) or 0.0)
        y = float(event.get("y", self.mouse_position[1]) or 0.0)
        self.mouse_position = (x, y)
        button = str(event.get("button") or "")
        self.last_mouse = {"x": x, "y": y, "dx": dx, "dy": dy, "button": button}
        if action == "move":
            self.mouse_delta = (self.mouse_delta[0] + dx, self.mouse_delta[1] + dy)
        elif button:
            self.buttons._change(button, action == "down")
        return True
