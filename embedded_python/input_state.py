"""Frame-local device state shared by all scripts in a game session."""
from types import MappingProxyType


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


class InputState:
    """Updated in queue order. Read the complete frame in a tick handler."""

    def __init__(self, set_text_input=None):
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
        self.begin_frame()
        self.keys._held.clear()
        self.scancodes._held.clear()
        self._logical_by_scan.clear()
        self.buttons._held.clear()
        self.mouse_position = (0.0, 0.0)
        self.last_mouse = {"x": 0.0, "y": 0.0, "dx": 0.0, "dy": 0.0, "button": ""}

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
            self._events.append(MappingProxyType(event))
            self.text += text
            return True
        if kind in ("keyDown", "keyUp"):
            code = event.get("code")
            if not code or (kind == "keyDown" and event.get("repeat")):
                return False
            self._events.append(MappingProxyType(event))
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
                        return True
            self.keys._change(str(code), down)
            return True
        if kind != "mouse":
            return False
        action = event.get("event")
        if action not in ("move", "down", "up", "wheel"):
            return False
        self._events.append(MappingProxyType(event))
        dx = float(event.get("dx") or 0.0)
        dy = float(event.get("dy") or 0.0)
        if action == "wheel":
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
