"""Frame scheduling and replay for the single-consumer game input stream."""
from dataclasses import dataclass
import json
import math
from pathlib import Path
import time

_FORMAT = "corona.input/1"
_MAX_PENDING = 4096


@dataclass(frozen=True)
class InputStats:
    capacity: int = 0
    queue_size: int = 0
    queue_peak: int = 0
    events_received: int = 0
    events_processed: int = 0
    events_merged: int = 0
    events_dropped: int = 0
    overflow_resets: int = 0
    latency_ms: float = 0
    processing_time_ms: float = 0
    injected: int = 0
    replayed: int = 0
    pending: int = 0


def _number(value):
    return type(value) in (int, float) and abs(value) < 1e100 and math.isfinite(value)


def _sample(event, source):
    """Validate a detached event before adding anything to the live stream."""
    if not isinstance(event, dict):
        raise ValueError("expected an input event")
    item = dict(event)
    kind = item.get("kind")
    if kind not in ("keyDown", "keyUp", "mouse", "text", "pointerState", "reset"):
        raise ValueError("unknown input kind")
    for key in ("code", "key", "scancode", "text", "event", "button"):
        if key in item and not isinstance(item[key], str):
            raise ValueError(f"invalid {key}")
    for key in ("device_id", "window_id", "timestamp_ns", "modifier_mask", "scancode_id", "clicks"):
        if key in item and (type(item[key]) is not int or not 0 <= item[key] < 2**64):
            raise ValueError(f"invalid {key}")
    for key in ("x", "y", "dx", "dy", "viewport_x", "viewport_y", "viewport_width",
                "viewport_height", "scale_x", "scale_y"):
        if key in item and not _number(item[key]):
            raise ValueError(f"invalid {key}")
    if kind in ("keyDown", "keyUp") and not item.get("code"):
        raise ValueError("key events require code")
    if kind == "text" and not item.get("text"):
        raise ValueError("empty text event")
    if kind == "mouse":
        if item.get("event") not in ("move", "wheel", "down", "up"):
            raise ValueError("invalid mouse action")
        if item["event"] in ("down", "up") and not item.get("button"):
            raise ValueError("mouse button required")
    if kind == "pointerState" and item.get("event") != "leave" and not {"x", "y"} <= item.keys():
        raise ValueError("pointer state requires a position")
    if isinstance(item.get("modifiers"), dict):
        item["modifiers"] = {k: bool(v) for k, v in item["modifiers"].items()}
    item["source"] = source
    return item


def _initial_state(data):
    if not isinstance(data, dict):
        raise ValueError("invalid initial input state")
    def scan(value):
        return isinstance(value, str) or (type(value) is int and value > 0)

    result = {}
    for name in ("keys", "scancodes", "buttons"):
        values = data.get(name, [])
        if not isinstance(values, list) or not all(scan(v) if name == "scancodes"
                                                   else isinstance(v, str) for v in values):
            raise ValueError(f"invalid held {name}")
        result[name] = set(values)
    layout = data.get("layout", [])
    if not isinstance(layout, list) or not all(isinstance(pair, (list, tuple)) and len(pair) == 2
            and scan(pair[0]) and isinstance(pair[1], str) for pair in layout):
        raise ValueError("invalid held key mapping")
    result["layout"] = dict(layout)
    for name, default in (("position", (0, 0)), ("window", (0, 0, 0, 0)), ("scale", (1, 1))):
        values = data.get(name, default)
        if not isinstance(values, (list, tuple)) or len(values) != len(default) or not all(map(_number, values)):
            raise ValueError(f"invalid initial {name}")
        result[name] = tuple(values)
    result["inside"] = bool(data.get("inside"))
    mask = data.get("modifier_mask", 0)
    if type(mask) is not int or not 0 <= mask < 128:
        raise ValueError("invalid initial modifiers")
    result["modifier_mask"] = mask
    return result


class _Replay:
    def __init__(self, clip, speed):
        if speed is not None and (not _number(speed) or speed <= 0):
            raise ValueError("speed must be positive")
        if isinstance(clip, (str, Path)):
            clip = json.loads(Path(clip).read_text(encoding="utf-8"))
        if not isinstance(clip, dict) or clip.get("format") != _FORMAT:
            raise ValueError("unsupported input recording")
        if not isinstance(clip.get("frames"), list) or not clip["frames"]:
            raise ValueError("empty input recording")
        self.initial = _initial_state(clip.get("initial", {}))
        self.frames = []
        last = 0
        for frame in clip["frames"]:
            if not isinstance(frame, dict) or not isinstance(frame.get("events"), list):
                raise ValueError("invalid input frame")
            at = frame.get("time")
            if not _number(at) or at < last or (not self.frames and at != 0):
                raise ValueError("invalid frame time")
            last = at
            mode = frame.get("mode")
            if mode not in ("relative", "absolute"):
                raise ValueError("invalid mouse mode")
            viewport = frame.get("viewport")
            if viewport is not None:
                if (not isinstance(viewport, (list, tuple)) or len(viewport) != 4 or
                        not all(map(_number, viewport)) or min(viewport[2:]) <= 0):
                    raise ValueError("invalid recorded viewport")
                viewport = tuple(viewport)
            self.frames.append((at, mode, bool(frame.get("text_active")), bool(frame.get("key_repeat")), viewport,
                                [_sample(e, "replay") for e in frame["events"]]))
        self.speed = speed
        self.index = 0
        self.paused = self.step = False
        self.elapsed = 0.0
        self.last = None

    def due(self, now):
        if self.paused and not self.step:
            self.last = None
            return
        if self.speed and self.last is not None:
            self.elapsed += max(0, now - self.last) * self.speed
        self.last = now
        while self.index < len(self.frames):
            at, mode, text, repeat, viewport, events = self.frames[self.index]
            if self.speed and not self.step and at > self.elapsed:
                break
            self.index += 1
            if self.step:
                self.elapsed, self.last, self.step = at, None, False
            yield mode, text, repeat, viewport, events
            if self.paused or self.speed is None:
                break


class InputStream:
    """Public operations shared by live and scripted input on the game thread."""

    def __init__(self, native_stats=None):
        self.frame_id = self._sequence = 0
        self._native_stats = native_stats
        self._processing_ms = 0
        self._injected = self._replayed = 0
        self._scheduled = {}
        self._pending = 0
        self._live_enabled = True
        self._recording = self._replay = None

    @property
    def live_enabled(self):
        return self._live_enabled

    @live_enabled.setter
    def live_enabled(self, value):
        value = bool(value)
        if self._live_enabled != value:
            self._live_enabled = value
            if not self.replaying:
                self.reset()

    @property
    def recording(self):
        return self._recording is not None

    @property
    def stats(self):
        native = self._native_stats() if self._native_stats else {}
        return InputStats(**native, processing_time_ms=self._processing_ms,
                          injected=self._injected, replayed=self._replayed, pending=self._pending)

    def inject(self, event, *, frame=None):
        self.inject_many([event], frame=frame)

    def inject_many(self, events, *, frame=None):
        if self.replaying:
            raise RuntimeError("stop replay before injecting input")
        frame = self.frame_id + 1 if frame is None else frame
        if type(frame) is not int or frame <= self.frame_id:
            raise ValueError("expected a future frame")
        batch = []
        for event in events:
            if self._pending + len(batch) >= _MAX_PENDING:
                raise OverflowError("scheduled input limit reached")
            batch.append(_sample(event, "synthetic"))
        if batch:
            self._scheduled.setdefault(frame, []).extend(batch)
            self._pending += len(batch)

    def start_recording(self):
        if self._recording is not None or self.replaying:
            raise RuntimeError("an input recording or replay is already active")
        self._initial = self._snapshot_input()
        self._recording = []
        self._first_time = None

    def stop_recording(self, path=None):
        if self._recording is None:
            raise RuntimeError("no active input recording")
        clip = {"format": _FORMAT, "initial": self._initial, "frames": self._recording}
        if path is not None:
            Path(path).write_text(json.dumps(clip, ensure_ascii=False, allow_nan=False), encoding="utf-8")
        self._recording = None
        return clip

    @property
    def replaying(self):
        return self._replay is not None

    def play(self, clip, *, speed=None):
        if self._recording is not None or self.replaying or self._pending:
            raise RuntimeError("finish recording, replay or scheduled input first")
        replay = _Replay(clip, speed)
        self._restore_input = (self.mouse.mode, self.text_active, self.key_repeat, self.mouse._viewport)
        self.reset()
        self._restore_snapshot(replay.initial)
        self._settings(*replay.frames[0][1:5])
        self._replay = replay

    def pause_replay(self):
        if self.replaying:
            self._replay.paused = True
            self._replay.last = None

    def resume_replay(self):
        if self.replaying:
            self._replay.paused = False

    def step_replay(self):
        if not self.replaying:
            raise RuntimeError("no replay to step")
        self.pause_replay()
        self._replay.step = True

    def _settings(self, mode, text, repeat, viewport):
        self.mouse._viewport = viewport
        if self.mouse.mode != mode:
            self.mouse.mode = mode
        self.key_repeat = repeat
        if text:
            self.start_text_input()
        else:
            self.stop_text_input()

    def stop_replay(self):
        if self.replaying:
            self._replay = None
            self.reset()
            self._settings(*self._restore_input)

    def cancel_pending(self):
        self.stop_replay()
        self._scheduled.clear()
        self._pending = 0

    def _deliver(self, events, dispatch):
        replay = self._replay
        for event in events:
            if self._replay is not replay:
                break
            if not isinstance(event, dict):
                continue
            if replay:
                self._replayed += 1
            elif event.get("source") == "synthetic":
                self._injected += 1
            self._sequence += 1
            dispatch(dict(event, frame_id=self.frame_id, sequence=self._sequence))

    def dispatch_frame(self, now, take, dispatch, paused=False):
        start = time.perf_counter_ns()
        self.frame_id += 1
        self.begin_frame()
        live = take() or ()
        batch = self._scheduled.pop(self.frame_id, [])
        self._pending -= len(batch)
        if self.replaying and self._replay.index == len(self._replay.frames):
            self.stop_replay()
        if not paused:
            if self.replaying or not self.live_enabled:
                live = [e for e in live if isinstance(e, dict) and e.get("kind") == "reset"]
            if self.replaying and live:
                self.stop_replay()
                self._deliver(live, dispatch)
            elif self.replaying:
                replay = self._replay
                for mode, text, repeat, viewport, events in replay.due(now):
                    self._settings(mode, text, repeat, viewport)
                    self._deliver(events, dispatch)
                    if self._replay is not replay:
                        break
            else:
                events = [*live, *batch] if batch or self.recording else live
                if self._recording is not None:
                    if self._first_time is None:
                        self._first_time = now
                    self._recording.append(dict(time=now - self._first_time, mode=self.mouse.mode,
                                                text_active=self.text_active, key_repeat=self.key_repeat,
                                                viewport=self.mouse._viewport,
                                                events=events))
                self._deliver(events, dispatch)
        self._processing_ms = (time.perf_counter_ns() - start) / 1e6
