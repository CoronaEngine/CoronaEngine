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


def _refresh(ctx):
    global _shown
    # A load restores globals but does not replay start or trigger events.
    state = (collected, math.ceil(remaining), running, _debug)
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
            markers.append([pos.x, pos.z, guid == _ELDER])
        ctx.set_hud("地图", json.dumps(markers))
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
    global running, _debug
    if event["code"] in ("KeyW", "KeyA", "KeyS", "KeyD"):
        running = True
    elif event["code"] == "KeyG":
        _debug = not _debug
    _refresh(ctx)


def enter(ctx, event):
    global collected
    guid = event["target"]
    if guid not in _SHARDS:
        return
    bit = 1 << _SHARDS.index(guid)
    if not collected & bit:
        collected |= bit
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
    global remaining
    if running:
        remaining = max(0.0, remaining - dt)
    _refresh(ctx)
    if remaining <= 0:
        ctx.lose()


HANDLERS = {
    "start": [_refresh],
    "key_down": [key_down],
    "trigger_enter": [enter],
    "interact": [interact],
    "tick": [tick],
}
