"""Blueprint vocabulary shared by the editor RPC and graph compiler.

Python owns events, control flow and expressions. SDK adapters preserve the
serialized IDs of older graphs and flatten compound values for the canvas.
"""
import json

from host import native
from interface_registry import InterfaceRegistry, SCALARS


def port(id, label, type, default=None):
    result = dict(id=id, label=label, type=type)
    if default is not None:
        result["default"] = default
    return result


def field(id, kind, label, default, options=None):
    result = dict(id=id, kind=kind, label=label, default=default)
    if options:
        result["options"] = [dict(value=value, label=text) for value, text in options]
    return result


def node(type, label, category, tooltip, inputs, outputs, fields=None):
    result = dict(type=type, label=label, category=category, tooltip=tooltip,
                  inputs=inputs, outputs=outputs)
    if fields:
        result["fields"] = fields
    return result


EXEC = port("exec", "执行", "exec")
THEN = port("then", "执行", "exec")
ACTOR = field("ACTOR", "actor", "对象", "0")
CAMERA = field("CAMERA_INDEX", "number", "相机序号", 0)
KEYS = [('Space', '空格'), ('Enter', '回车'), ('Escape', 'Esc'), ('KeyW', 'W'), ('KeyA', 'A'), ('KeyS', 'S'), ('KeyD', 'D'), ('ArrowUp', '上'), ('ArrowDown', '下'), ('ArrowLeft', '左'), ('ArrowRight', '右'), ('KeyJ', 'J'), ('KeyK', 'K')]

PYTHON_NODES = (
    node('on_start', '当游戏开始', 'events', '游戏开始后执行一次',
         [],
         [port('then', '开始', 'exec')]),
    node('on_tick', '每帧执行', 'events', '每一帧执行一次',
         [],
         [port('then', '每帧', 'exec')]),
    node('on_key_down', '当按下键', 'events', '按下指定键时执行；按住不放会重复触发',
         [],
         [port('then', '按下', 'exec')],
         [field('KEY', 'key', '按键', 'Space', KEYS)]),
    node('on_key_up', '当松开键', 'events', '松开指定键时执行一次',
         [],
         [port('then', '松开', 'exec')],
         [field('KEY', 'key', '按键', 'Space', KEYS)]),
    node('log', '打印日志', 'actions', '把内容输出到运行日志',
         [EXEC, port('TEXT', '内容', 'any', '你好')],
         [THEN]),
    node('wait', '延时', 'actions', '暂停该蓝图一段时间（单位：秒）',
         [EXEC, port('SECONDS', '秒', 'number', 1)],
         [THEN]),
    node('set_var', '设置变量', 'variables', '把变量设成指定内容；没有变量时先在右栏新建',
         [EXEC, port('VALUE', '值', 'any', '')],
         [THEN],
         [field('VAR', 'variable', '变量', '')]),
    node('change_var', '修改变量', 'variables', '在变量原来的数值上加减乘',
         [EXEC, port('VALUE', '值', 'number', 1)],
         [THEN],
         [field('VAR', 'variable', '变量', ''), field('OP', 'select', '运算', 'ADD', [('ADD', '+'), ('SUB', '-'), ('MUL', '×')])]),
    node('get_var', '变量值', 'variables', '读取变量的当前值',
         [],
         [port('value', '值', 'any')],
         [field('VAR', 'variable', '变量', '')]),
    node('branch', '分支', 'control', '条件为真走「真」出口，否则走「假」出口',
         [EXEC, port('COND', '条件', 'boolean', 'true')],
         [port('then', '真', 'exec'), port('else', '假', 'exec')]),
    node('repeat', '重复', 'control', '把「循环体」重复执行指定次数，结束后走「结束」',
         [EXEC, port('TIMES', '次数', 'number', 3)],
         [port('body', '循环体', 'exec'), port('done', '结束', 'exec')]),
    node('while', '当条件成立重复', 'control', '条件为真时反复执行「循环体」，为假后走「结束」',
         [EXEC, port('COND', '条件', 'boolean', 'true')],
         [port('body', '循环体', 'exec'), port('done', '结束', 'exec')]),
    node('break', '跳出循环', 'control', '立即离开当前循环',
         [EXEC],
         []),
    node('number', '数字', 'math', '一个固定的数字',
         [],
         [port('value', '结果', 'number')],
         [field('NUM', 'number', '值', 0)]),
    node('arithmetic', '四则运算', 'math', '两个数字做加减乘除、取余或乘方',
         [port('A', 'A', 'number', 0), port('B', 'B', 'number', 0)],
         [port('value', '结果', 'number')],
         [field('OP', 'select', '运算', 'ADD', [('ADD', '+'), ('SUB', '-'), ('MUL', '×'), ('DIV', '÷'), ('MOD', '%'), ('POW', '^')])]),
    node('math_round', '取整/绝对值', 'math', '对数字做取整、绝对值或开方',
         [port('NUM', '数字', 'number', 0)],
         [port('value', '结果', 'number')],
         [field('OP', 'select', '运算', 'FLOOR', [('FLOOR', '取整'), ('ROUND', '四舍五入'), ('CEIL', '向上取整'), ('ABS', '绝对值'), ('SQRT', '平方根')])]),
    node('random_int', '随机整数', 'math', '包含两端的随机整数',
         [port('MIN', '最小', 'number', 1), port('MAX', '最大', 'number', 10)],
         [port('value', '结果', 'number')]),
    node('random_float', '随机小数', 'math', '在区间内取随机小数',
         [port('MIN', '最小', 'number', 0), port('MAX', '最大', 'number', 1)],
         [port('value', '结果', 'number')]),
    node('compare', '比较', 'logic', '比较两个数字，得到真或假',
         [port('A', 'A', 'number', 0), port('B', 'B', 'number', 0)],
         [port('value', '结果', 'boolean')],
         [field('OP', 'select', '比较', 'EQ', [('EQ', '='), ('NEQ', '≠'), ('LT', '<'), ('LTE', '≤'), ('GT', '>'), ('GTE', '≥')])]),
    node('logic_op', '与/或', 'logic', '两个条件同时成立（且）或任一成立（或）',
         [port('A', 'A', 'boolean', 'true'), port('B', 'B', 'boolean', 'false')],
         [port('value', '结果', 'boolean')],
         [field('OP', 'select', '运算', 'AND', [('AND', '且'), ('OR', '或')])]),
    node('not', '非', 'logic', '把真变成假、假变成真',
         [port('A', '条件', 'boolean', 'true')],
         [port('value', '结果', 'boolean')]),
    node('bool', '真值', 'logic', '固定的真或假',
         [],
         [port('value', '结果', 'boolean')],
         [field('BOOL', 'select', '值', 'true', [('true', '真'), ('false', '假')])]),
    node('text', '文本', 'text', '一段固定文本',
         [],
         [port('value', '结果', 'text')],
         [field('TEXT', 'text', '值', '你好')]),
    node('join', '拼接文本', 'text', '把两个文本接成一个',
         [port('A', 'A', 'text', '你好'), port('B', 'B', 'text', '世界')],
         [port('value', '结果', 'text')]),
    node('length', '文本长度', 'text', '文本包含多少个字符',
         [port('TEXT', '文本', 'text', '你好')],
         [port('value', '结果', 'number')]),
    node('contains', '文本包含', 'text', '前一段文本里是否出现后一段',
         [port('TEXT', '文本', 'text', '你好世界'), port('PART', '部分', 'text', '世界')],
         [port('value', '结果', 'boolean')]),
    node('on_interact', '当交互', 'events', '靠近可交互对象并按 E 时执行',
         [],
         [port('then', '交互', 'exec')]),
    node('win', '胜利', 'actions', '宣布胜利并结束本关',
         [EXEC],
         [THEN]),
    node('lose', '失败', 'actions', '宣布失败并结束本关',
         [EXEC],
         [THEN]),
    node('on_message', '当收到消息', 'events', '收到广播消息时执行',
         [],
         [port('then', '收到', 'exec')],
         [field('MESSAGE', 'text', '消息', 'ping')]),
    node('on_mouse_down', '当鼠标按下', 'events', '按下鼠标键时执行',
         [],
         [port('then', '按下', 'exec')],
         [field('BUTTON', 'select', '鼠标键', 'left', [('left', '左键'), ('right', '右键'), ('middle', '中键')])]),
    node('on_mouse_up', '当鼠标松开', 'events', '松开鼠标键时执行',
         [],
         [port('then', '松开', 'exec')],
         [field('BUTTON', 'select', '鼠标键', 'left', [('left', '左键'), ('right', '右键'), ('middle', '中键')])]),
    node('set_hud', '设置界面文字', 'actions', '把文字写进界面槽位；分数/血量用变量拼',
         [EXEC, port('SLOT', '槽位', 'text', '分数'), port('TEXT', '内容', 'any', '')],
         [THEN]),
    node('broadcast', '广播消息', 'actions', '向所有蓝图广播一条消息',
         [EXEC, port('MESSAGE', '消息', 'text', 'ping')],
         [THEN]),
    node('on_animation_end', '当动画结束', 'events', '非循环动画播放到结尾时执行一次',
         [],
         [THEN],
         [ACTOR]),
    node('on_asset_ready', '当对象就绪', 'events', '对象的模型和动画加载完成时执行一次',
         [],
         [THEN],
         [ACTOR]),
    node('on_trigger_enter', '当进入区域', 'events', '对象进入 game.json 配置的触发区域时执行一次',
         [],
         [THEN],
         [ACTOR]),
    node('on_trigger_exit', '当离开区域', 'events', '对象离开触发区域时执行一次',
         [],
         [THEN],
         [ACTOR]),
)

EVENT_NODE_KIND = {n["type"]: n["type"].removeprefix("on_")
                   for n in PYTHON_NODES if n["category"] == "events"}

SDK_ADAPTERS = (
    node('move_actor', '移动对象', 'actions', '按世界坐标位移移动对象（单位：米）',
         [EXEC, port('DX', 'x', 'number', 0), port('DY', 'y', 'number', 0), port('DZ', 'z', 'number', 0)],
         [THEN],
         [ACTOR]),
    node('set_position', '设置对象位置', 'actions', '把对象放到指定位置（单位：米）',
         [EXEC, port('X', 'x', 'number', 0), port('Y', 'y', 'number', 0), port('Z', 'z', 'number', 0)],
         [THEN],
         [ACTOR]),
    node('set_rotation', '设置对象旋转', 'actions', '设置对象的欧拉角（单位：度）',
         [EXEC, port('PITCH', '俯仰', 'number', 0), port('YAW', '偏航', 'number', 0), port('ROLL', '翻滚', 'number', 0)],
         [THEN],
         [ACTOR]),
    node('set_scale', '设置对象缩放', 'actions', '设置对象的缩放倍数，1 表示原始大小',
         [EXEC, port('SX', 'x', 'number', 1), port('SY', 'y', 'number', 1), port('SZ', 'z', 'number', 1)],
         [THEN],
         [ACTOR]),
    node('set_visible', '显示/隐藏对象', 'actions', '显示或隐藏对象',
         [EXEC],
         [THEN],
         [ACTOR, field('VISIBLE', 'select', '状态', 'true', [('true', '显示'), ('false', '隐藏')])]),
    node('create_actor', '创建对象', 'actions', '按模型路径创建对象；模型需先在资产面板导入',
         [EXEC, port('X', 'x', 'number', 0), port('Y', 'y', 'number', 0), port('Z', 'z', 'number', 0)],
         [THEN],
         [field('MODEL', 'text', '模型', 'assets/wolf/fbx/Wolf.fbx')]),
    node('destroy_actor', '删除对象', 'actions', '从场景里删除该对象',
         [EXEC],
         [THEN],
         [ACTOR]),
    node('switch_camera', '切换相机', 'actions', '把当前渲染相机切换成场景里的第几个相机（从 0 数）',
         [EXEC],
         [THEN],
         [CAMERA]),
    node('play_animation', '播放动画', 'actions', '让对象播放模型自带的动画片段',
         [EXEC, port('BLEND', '过渡秒数', 'number', 0.2)],
         [THEN],
         [ACTOR, field('CLIP', 'text', '动画名', '')]),
    node('play_sound', '播放音效', 'actions', '播放一个音频文件；来源对象留空表示场景音',
         [EXEC, port('VOLUME', '音量', 'number', 1)],
         [THEN],
         [field('PATH', 'text', '音频', ''), field('LOOP', 'select', '循环', 'false', [('true', '循环'), ('false', '一次')]), field('SOURCE', 'actor', '来源对象', '0')]),
    node('get_position', '对象位置', 'actions', '读取对象当前的世界坐标（米）',
         [],
         [port('X', 'x', 'number'), port('Y', 'y', 'number'), port('Z', 'z', 'number')],
         [ACTOR]),
    node('pause_animation', '暂停/继续动画', 'actions', '冻结或恢复对象的动画播放',
         [EXEC],
         [THEN],
         [ACTOR, field('PAUSED', 'select', '暂停', 'true', [('true', '真'), ('false', '假')])]),
    node('stop_animation', '停止动画', 'actions', '停止播放并回到绑定姿态',
         [EXEC],
         [THEN],
         [ACTOR]),
    node('set_animation_speed', '设置动画速度', 'actions', '0 冻结，1 正常，2 两倍速',
         [EXEC, port('SPEED', '速度', 'number', 1)],
         [THEN],
         [ACTOR]),
    node('set_animation_loop', '设置动画循环', 'actions', '关闭循环后播完会触发「当动画结束」',
         [EXEC],
         [THEN],
         [ACTOR, field('LOOP', 'select', '循环', 'true', [('true', '真'), ('false', '假')])]),
)

# The left side is a persisted graph ID. Only the reflected member can
# enable an adapter. Additional dependencies cover compound SDK operations.
_PROPERTIES = {
    "move_actor": ("position", "Vec3", "vec3"),
    "set_position": ("position", "Vec3", "vec3"),
    "get_position": ("position", "Vec3", None),
    "set_rotation": ("rotation", "Rotation", "rotation"),
    "set_scale": ("transform", "Transform", "vec3"),
    "set_visible": ("visible", "bool", None),
}
_COMPOUND = {
    "create_actor": (("actor_desc", "geometry_desc", "transform", "vec3"),
                     ("string", "string", "ActorDesc")),
    "play_sound": (("sound_desc",), ("SoundDesc", "uint32")),
}
# Legacy field/port names in parameter order.
_METHODS = {
    "Actor.destroy": ("destroy_actor", ()),
    "Camera.activate": ("switch_camera", ()),
    "Actor.play_animation": ("play_animation", ("CLIP", "BLEND")),
    "Actor.pause_animation": ("pause_animation", ("PAUSED",)),
    "Actor.stop_animation": ("stop_animation", ()),
    "Actor.set_animation_speed": ("set_animation_speed", ("SPEED",)),
    "Actor.set_animation_loop": ("set_animation_loop", ("LOOP",)),
}
_PORT_TYPES = {bool: "boolean", str: "text", int: "number", float: "number"}
_DEFAULT = {"boolean": "false", "text": "", "number": 0}
_RECEIVERS = {"Actor": [ACTOR], "Camera": [CAMERA], "Scene": []}


def _method(member, adapters):
    """Expose commands with scalar inputs supported by the canvas."""
    if not member.command:
        return None
    params = member.parameters
    kinds = [_PORT_TYPES[SCALARS[t]] for t in member.reflection["parameter_types"]]
    path = member.path
    if path in _METHODS:
        type_id, ids = _METHODS[path]
        entry = adapters[type_id]
        expected = {p["id"]: p["type"] for p in entry["inputs"]}
        expected.update({f["id"]: "boolean" if f["kind"] == "select" else f["kind"]
                         for f in entry.get("fields", [])})
        if [expected[key] for key in ids] != kinds:
            return None
    else:
        ids = ["arg_" + p.name for p in params]
        inputs = [EXEC]
        for key, param, kind in zip(ids, params, kinds):
            default = param.default if param.default is not param.empty else _DEFAULT[kind]
            if isinstance(default, bool):
                default = str(default).lower()
            inputs.append(port(key, param.name, kind, default))
        entry = node("sdk." + path, path, "actions", member.doc or path,
                     inputs, [THEN], _RECEIVERS[member.owner])
    args = [(key, p.name if p.kind == p.KEYWORD_ONLY else "") for key, p in zip(ids, params)]
    return dict(entry, call=args)


def build_catalog(sdk):
    registry = InterfaceRegistry(sdk)
    adapters = {n["type"]: n for n in SDK_ADAPTERS}

    def constructor(name):
        return registry.has_function(name, "blueprint")

    def nodes(member):
        owner, name, path = member.owner, member.name, member.path
        fields = _RECEIVERS[owner]
        meta = member.reflection
        if member.kind == "method":
            if owner == "Scene" and name in _COMPOUND:
                constructors, signature = _COMPOUND[name]
                if (tuple(meta["parameter_types"]) == signature
                        and all(constructor(fn) for fn in constructors)):
                    yield adapters[name]
            elif path != "Scene.destroy":
                entry = _method(member, adapters)
                if entry:
                    yield entry
        elif member.kind == "property":
            writable = meta.get("writable")
            if owner == "Actor":
                for key, (prop, typ, ctor) in _PROPERTIES.items():
                    if (name == prop and meta["type"] == typ and (not ctor or constructor(ctor))
                            and (key == "get_position" or writable)):
                        yield adapters[key]
            kind = _PORT_TYPES.get(member.scalar_type)
            if kind:
                yield node("sdk.get." + path, "读取 " + path, "actions", path, [],
                         [port("value", name, kind)], fields)
                if writable and path != "Actor.visible":
                    yield node("sdk.set." + path, "设置 " + path, "actions", path,
                             [EXEC, port("value", name, kind, _DEFAULT[kind])], [THEN], fields)

    def generate(member):
        for entry in nodes(member):
            yield entry["type"], dict(entry, source="engine", member=member.path)

    extensions = ((n["type"], None, dict(n, source="python")) for n in PYTHON_NODES)
    return registry.project("blueprint", extensions, generate)


def current_catalog():
    # Reflection bindings can be replaced after startup. Snapshot once per
    # request so that every edge and expression sees the same signatures.
    return build_catalog(native.load())


def describe_catalog(entries):
    return {"nodes": [{k: v for k, v in entry.items() if k != "call"}
                      for entry in entries.values()], "start": "on_start"}


if __name__ == "__main__":
    print(json.dumps(describe_catalog(build_catalog(None))))
