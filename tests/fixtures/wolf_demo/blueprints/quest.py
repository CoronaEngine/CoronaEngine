"""WolfDemo gameplay. Public scalar globals are persisted by GameRuntime."""
import json
import math

_ELDER = "g-wolf-elder-0001"
_SHARDS = ("g-shard-0", "g-shard-1", "g-shard-2")
_ALL = (1 << len(_SHARDS)) - 1

collected = 0
remaining = 60.0
running = False
_debug = False
_shown = None
_NAMES = ("西坡", "北岭", "东坡")
_expanded = False
_toast_time = 0.0
_last_key = "—"
tracked = -1


def _map(ctx, opened):
    global _expanded
    _expanded = opened
    mouse = ctx.input.mouse
    mouse.mode = "absolute" if opened else "relative"
    mouse.cursor = "pointer" if opened else "default"
    _refresh(ctx)


def _select(ctx, index):
    global tracked
    if index >= 0 and collected & (1 << index):
        return
    tracked = index
    if _expanded:
        _map(ctx, False)
    else:
        _refresh(ctx)


def mouse_down(ctx, event):
    if not _expanded:
        return
    if event["button"] == "right":
        _map(ctx, False)
        return
    if event["button"] != "left":
        return
    # Match the map canvas in ui/index.html, regardless of window aspect or DPI.
    mouse = ctx.input.mouse
    w, h = mouse.viewport[2:]
    side = min(w, h) * 0.74
    if side <= 0 or not mouse.inside_viewport:
        return
    x, y = mouse.viewport_position
    wx = (x - w / 2) * 26 / side
    wz = 9 - (y - h / 2) * 26 / side
    for index, guid in enumerate(_SHARDS):
        actor = ctx.actor(guid)
        if actor and math.hypot(wx - actor.position.x, wz - actor.position.z) <= 1.7:
            _select(ctx, index)
            return


def _refresh(ctx):
    global _shown
    # A load restores globals but does not replay start or trigger events.
    state = (collected, math.ceil(remaining), running, _debug, tracked, _expanded)
    if state == _shown:
        return
    if _shown is None or _shown[0] != collected:
        markers = []
        for index, guid in enumerate((*_SHARDS, _ELDER)):
            actor = ctx.actor(guid)
            if actor is None:
                continue
            pos = actor.position
            if guid != _ELDER:
                # Move the phantom below the floor instead of changing scene
                # visibility, which can force a full render scene rebuild.
                taken = collected & (1 << index)
                height = -4.0 if taken else 0.0
                if pos.y != height:
                    actor.position = ctx.sdk.vec3(pos.x, height, pos.z)
                if taken:
                    continue
            markers.append([pos.x, pos.z, guid == _ELDER, index, actor.name])
        ctx.set_hud("地图", json.dumps(markers))
    ctx.set_hud("展开", "1" if _expanded else "0")
    ctx.set_hud("追踪", str(tracked))
    ctx.set_hud("星晶", str(collected.bit_count()))
    ctx.set_hud("倒计时", str(math.ceil(remaining)))
    ctx.set_hud("调试", "1" if _debug else "0")
    if not running:
        goal = "移动开始 · 靠近金色星晶自动收集"
    elif collected == _ALL:
        goal = "前往北方，面向长老按 E"
    else:
        goal = "集齐三枚星晶，送到北方的长老身边"
    ctx.set_hud("目标", goal)
    _shown = state


def key_down(ctx, event):
    global running, _debug, _last_key
    code = event["code"]
    _last_key = f"{event.get('scancode', '—')} → {code}"
    if code == "KeyM":
        _map(ctx, not _expanded)
    elif code == "Escape" and _expanded:
        _map(ctx, False)
    elif code in ("Digit1", "Digit2", "Digit3"):
        _select(ctx, int(code[-1]) - 1)
    elif code == "Digit0":
        _select(ctx, -1)
    elif code in ("KeyW", "KeyA", "KeyS", "KeyD"):
        running = True
    elif event["code"] == "KeyG":
        _debug = not _debug
    _refresh(ctx)


def enter(ctx, event):
    global collected, tracked, _toast_time
    guid = event["target"]
    if guid not in _SHARDS:
        return
    bit = 1 << _SHARDS.index(guid)
    if not collected & bit:
        collected |= bit
        index = _SHARDS.index(guid)
        if tracked == index:
            tracked = -1
        if collected == _ALL and _expanded:
            _map(ctx, False)
        _toast_time = 1.7
        ctx.set_hud("拾取", f"{_NAMES[index]} · 星晶 +1")
        ctx.log(f"wolf.pickup target={guid} count={collected.bit_count()}")
        _refresh(ctx)


def interact(ctx, event):
    if event["target"] != _ELDER:
        return
    if collected == _ALL and remaining > 0:
        ctx.win()
    else:
        ctx.set_hud("提示", f"长老：还差 {len(_SHARDS) - collected.bit_count()} 枚星晶")


def tick(ctx, dt):
    global remaining, _toast_time, tracked
    inputs = ctx.input
    if inputs.cancelled and _expanded:
        _map(ctx, False)
    controller = getattr(ctx, "controller", None)
    if controller is not None:
        ctx.set_hud("朝向", f"{controller.facing_yaw:.4f}")
    if _expanded and inputs.wheel[1]:
        choices = [-1] + [i for i in range(len(_SHARDS)) if not collected & (1 << i)]
        direction = 1 if inputs.wheel[1] < 0 else -1
        tracked = choices[(choices.index(tracked) + direction) % len(choices)]
    if _toast_time > 0:
        _toast_time -= dt
        if _toast_time <= 0:
            ctx.set_hud("拾取", "")
    if _debug:
        mods = " ".join(k.upper() for k, on in vars(inputs.modifiers).items() if on) or "—"
        dx, dy = inputs.mouse.delta
        stats = inputs.stats
        ctx.set_hud("输入", f"物理 / 逻辑  {_last_key}    {mods}\n"
                    f"鼠标  {inputs.mouse.mode}    Δ {dx:.1f}, {dy:.1f}    滚轮 {inputs.wheel[1]:g}\n"
                    f"输入帧 {inputs.frame_id}    队列 {stats.queue_size}/{stats.capacity}    峰值 {stats.queue_peak}\n"
                    f"合并 {stats.events_merged}    丢弃 {stats.events_dropped}    重置 {stats.overflow_resets}\n"
                    f"排队 {stats.latency_ms:.2f} ms    处理 {stats.processing_time_ms:.2f} ms")
    if running:
        remaining = max(0.0, remaining - dt)
    _refresh(ctx)
    if remaining <= 0:
        ctx.lose()


HANDLERS = {
    "start": [_refresh],
    "key_down": [key_down],
    "mouse_down": [mouse_down],
    "trigger_enter": [enter],
    "interact": [interact],
    "tick": [tick],
}
