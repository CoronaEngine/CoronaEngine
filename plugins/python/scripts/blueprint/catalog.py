"""Blueprint vocabulary shared by the editor RPC and graph compiler.

Python owns events, control flow and expressions. SDK adapters preserve the
serialized IDs of older graphs and flatten compound values for the canvas.
"""
import json
from inspect import signature

from host import native
from shared.interface_registry import InterfaceRegistry, SCALARS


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
KEYS = [("*", "任意键"), ("Space", "空格"), ("Enter", "回车"), ("Escape", "Esc"),
        *((f"Key{c}", c) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"),
        *((f"Digit{i}", str(i)) for i in range(10)),
        *((f"F{i}", f"F{i}") for i in range(1, 25)),
        *((k, k) for k in "ArrowUp ArrowDown ArrowLeft ArrowRight ShiftLeft ShiftRight ControlLeft ControlRight AltLeft AltRight Tab Backspace Delete Home End PageUp PageDown".split())]
BUTTONS = [("left", "左键"), ("right", "右键"), ("middle", "中键"), ("x1", "侧键一"), ("x2", "侧键二")]
KEY_DATA = [port("code", "逻辑键", "text"), port("scancode", "物理键", "text"),
            port("scancode_id", "扫描码", "number")]
MOUSE_DATA = [port("x", "横坐标", "number"), port("y", "纵坐标", "number")]
TARGET = port("target", "对象 ID", "text")


def numbers(*names):
    return [port(name, name, "number", 0) for name in names]


def choice(name, label, values):
    return field(name, "select", label, values[0], [(v, v) for v in values])


def outputs(items):
    return [port(key, label, kind) for key, label, kind in items]


INPUT_VALUES = {
    "input_frame": ("帧输入", [
        ("frame_id", "输入帧", "number"), ("cancelled", "已取消", "boolean"),
        ("text", "输入文本", "text"), ("text_active", "正在输入", "boolean")]),
    "input_modifiers": ("修饰键", [(k, k, "boolean") for k in
                                   ("ctrl", "shift", "alt", "meta", "caps_lock", "num_lock", "scroll_lock")]),
    "input_stats": ("输入统计", [(k, k, "number") for k in
                               ("queue_size", "capacity", "queue_peak", "events_merged", "events_dropped",
                                "overflow_resets", "latency_ms", "processing_time_ms")]),
    "mouse_state": ("鼠标状态", [("mode", "模式", "text"), ("visible", "显示", "boolean"),
                                 ("confined", "限制", "boolean"), ("cursor", "光标", "text"),
                                 ("inside_viewport", "位于视口", "boolean")]),
}
MOUSE_PAIRS = {"position": "窗口坐标", "pixel_position": "像素坐标", "delta": "移动增量",
               "viewport_position": "视口坐标", "normalized_position": "归一化坐标", "wheel": "滚轮"}
MATH_FUNCTIONS = {"sin": 1, "cos": 1, "tan": 1, "degrees": 1, "radians": 1, "atan2": 2,
                  "min": 2, "max": 2, "hypot": 2, "clamp": 3, "lerp": 3}
ANIMATION_OUTPUTS = [("current_clip", "当前片段", "text"), ("target_clip", "目标片段", "text"),
                     ("time_seconds", "播放时间", "number"), ("transition_weight", "混合权重", "number"),
                     ("speed_scale", "速度", "number"), ("paused", "暂停", "boolean"),
                     ("loop", "循环", "boolean"), ("finished", "结束", "boolean"),
                     ("load_status", "加载状态", "text"), ("load_error", "错误", "text")]


PYTHON_NODES = (
    node("on_control", "控制器更新前", "events", "接管默认控制器更新；视角增量已排除绝对鼠标模式",
         [], [THEN, *numbers("dt", "dx", "dy")]),
    node("update_controller", "更新控制器", "actions", "使用项目按键绑定和指定的时间与视角增量更新控制器",
         [EXEC, *numbers("dt", "dx", "dy")], [THEN]),
    node("controller_state", "控制器姿态", "actions", "读取角度（弧度）",
         [], numbers("yaw", "pitch", "facing_yaw")),
    *(node(kind, label, "actions", label, [], outputs(items))
      for kind, (label, items) in INPUT_VALUES.items()),
    *(node("mouse_" + key, label, "actions", label, [], numbers("X", "Y"))
      for key, label in MOUSE_PAIRS.items()),
    node("mouse_viewport", "鼠标视口", "actions", "窗口坐标", [], numbers("X", "Y", "W", "H")),
    *(node(kind, label, "actions", hint, [port("code", "编码", "text", default)],
           outputs([("pressed", "刚按下", "boolean"), ("held", "按住", "boolean"),
                    ("released", "刚松开", "boolean")]))
      for kind, label, hint, default in [
          ("input_key", "键盘状态", "逻辑键，如 KeyW", "KeyW"),
          ("input_scan", "物理键状态", "扫描码名称，如 W", "W"),
          ("input_button", "鼠标按键状态", "left/right/middle/x1/x2", "left")]),
    *(node("set_mouse_" + prop, label, "actions", hint,
           [EXEC, port("value", label, kind, default)], [THEN])
      for prop, label, hint, kind, default in [
          ("mode", "鼠标模式", "absolute 或 relative", "text", "relative"),
          ("cursor", "光标样式", "default、pointer 等", "text", "default"),
          ("visible", "显示光标", "控制光标显示", "boolean", "true"),
          ("confined", "限制光标", "限制在窗口内", "boolean", "false")]),
    node("set_mouse_position", "设置鼠标位置", "actions", "窗口坐标", [EXEC, *numbers("X", "Y")], [THEN]),
    node("set_mouse_viewport", "设置鼠标视口", "actions", "设置视口范围", [EXEC, *numbers("X", "Y", "W", "H")], [THEN]),
    node("reset_mouse_viewport", "重置鼠标视口", "actions", "恢复窗口范围", [EXEC], [THEN]),
    node("set_cursor_rgba", "自定义光标", "actions", "逐像素 RGBA8 十六进制，尺寸不超过 256",
         [EXEC, port("width", "宽", "number", 1), port("height", "高", "number", 1),
          port("rgba", "像素", "text", "FFFFFFFF"), *numbers("hot_x", "hot_y")], [THEN]),
    node("inject_key", "注入按键", "actions", "在下一输入帧派发按键",
         [EXEC, port("code", "逻辑键", "text", "KeyW"), port("scan", "物理键", "text", ""),
          port("down", "按下", "boolean", "true")], [THEN]),
    node("inject_mouse", "注入鼠标", "actions", "滚轮使用 dx、dy，按键使用 button",
         [EXEC, port("button", "鼠标键", "text", "left"), *numbers("x", "y", "dx", "dy")],
         [THEN], [choice("action", "动作", ["move", "wheel", "down", "up"])]),
    node("inject_text", "注入输入文本", "actions", "需要开启文本输入",
         [EXEC, port("text", "文本", "text", "")], [THEN]),
    node("input_record", "开始录制输入", "actions", "从当前输入状态开始录制", [EXEC], [THEN]),
    node("input_record_stop", "结束录制输入", "actions", "记录保留在本次游戏会话中", [EXEC], [THEN]),
    node("input_recording", "输入录制状态", "actions", "获取最新一次录制的 JSON 和当前状态", [],
         outputs([("recording", "录制中", "boolean"), ("replaying", "回放中", "boolean"),
                  ("clip", "录制内容", "text")])),
    node("input_play", "回放输入", "actions", "留空使用会话内最近一次录制，速度 0 按帧回放",
         [EXEC, port("clip", "录制 JSON", "text", ""), port("speed", "速度", "number", 0)], [THEN]),
    node("input_replay", "控制回放", "actions", "暂停、继续、单步或停止回放", [EXEC], [THEN],
         [choice("action", "操作", ["pause", "resume", "step", "stop"])]),
    node("set_live_input", "实时输入开关", "actions", "控制是否接收真实设备输入",
         [EXEC, port("active", "开启", "boolean", "true")], [THEN]),
    node("text_input", "文本输入开关", "actions", "开启或关闭文本输入",
         [EXEC, port("active", "开启", "boolean", "true")], [THEN]),
    node("bit_test", "测试二进制位", "math", "按从零开始的索引读取整数的一位",
         numbers("value", "index"), [port("set", "已设置", "boolean")]),
    node("bit_count", "统计置位数", "math", "计算整数中值为一的位数",
         numbers("A"), [port("value", "数量", "number")]),
    node("select_value", "选择值", "logic", "按条件返回一个值",
         [port("COND", "条件", "boolean"), port("A", "真", "any"), port("B", "假", "any")],
         [port("value", "结果", "any")]),
    node("equals", "值相等", "logic", "比较文本、数字或布尔值",
         [port("A", "A", "any"), port("B", "B", "any")], [port("value", "结果", "boolean")]),
    node("format_text", "文本模板", "text", "使用 $A 到 $F 插入数据，$$ 表示美元符号",
         [port(k, k, "any") for k in "ABCDEF"], [port("value", "文本", "text")],
         [field("TEMPLATE", "text", "模板", "$A")]),
    node("json_value", "转 JSON", "text", "将值转为 JSON 文本",
         [port("A", "值", "any")], [port("value", "文本", "text")]),
    *(node("math_" + key, key, "math", "弧度制，clamp(A, 下限, 上限)，lerp(起点, 终点, 比例)",
           numbers(*"ABC"[:count]), [port("value", "结果", "number")])
      for key, count in MATH_FUNCTIONS.items()),
    *(node("vector" + str(dim), f"{dim}D 向量运算", "math", "按分量输入输出，零向量归一化返回零",
           numbers(*("A" + c for c in "XYZ"[:dim]), *("B" + c for c in "XYZ"[:dim]), "factor"),
           numbers(*"XYZ"[:dim], "length", "dot", "distance"),
           [choice("OP", "分量运算", ["normalize", "add", "subtract", "scale", "lerp"] +
                   (["cross"] if dim == 3 else []))]) for dim in (2, 3)),

    node('on_start', '当游戏开始', 'events', '游戏开始后执行一次',
         [],
         [port('then', '开始', 'exec')]),
    node('on_tick', '每帧执行', 'events', '每一帧执行一次',
         [],
         [THEN, port('dt', '帧时间（秒）', 'number')]),
    node('on_key_down', '当按下键', 'events', '按键按下时执行一次',
         [],
         [THEN, *KEY_DATA],
         [field('KEY', 'key', '按键', 'Space', KEYS)]),
    node('on_key_up', '当松开键', 'events', '松开指定键时执行一次',
         [],
         [THEN, *KEY_DATA],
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
         [THEN, TARGET]),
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
         [THEN, *MOUSE_DATA],
         [field('BUTTON', 'select', '鼠标键', 'left', BUTTONS)]),
    node('on_mouse_up', '当鼠标松开', 'events', '松开鼠标键时执行',
         [],
         [THEN, *MOUSE_DATA],
         [field('BUTTON', 'select', '鼠标键', 'left', BUTTONS)]),
    node('set_hud', '设置界面文字', 'actions', '把文字写进界面槽位；分数/血量用变量拼',
         [EXEC, port('SLOT', '槽位', 'text', '分数'), port('TEXT', '内容', 'any', '')],
         [THEN]),
    node('broadcast', '广播消息', 'actions', '向所有蓝图广播一条消息',
         [EXEC, port('MESSAGE', '消息', 'text', 'ping')],
         [THEN]),
    node('on_animation_end', '当动画结束', 'events', '非循环动画播放到结尾时执行一次',
         [],
         [THEN, TARGET, port('clip', '片段 ID', 'text')],
         [ACTOR]),
    node('on_asset_ready', '当对象就绪', 'events', '对象的模型和动画加载完成时执行一次',
         [],
         [THEN, TARGET],
         [ACTOR]),
    node('on_trigger_enter', '当进入区域', 'events', '对象进入 game.json 配置的触发区域时执行一次',
         [],
         [THEN, TARGET],
         [ACTOR]),
    node('on_trigger_exit', '当离开区域', 'events', '对象离开触发区域时执行一次',
         [],
         [THEN, TARGET],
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
         [EXEC, port('CLIP', '动画名或 ID', 'text', ''), port('BLEND', '过渡秒数', 'number', 0.2)],
         [THEN],
         [ACTOR]),
    node('play_sound', '播放音效', 'actions', '播放一个音频文件；来源对象留空表示场景音',
         [EXEC, port('VOLUME', '音量', 'number', 1)],
         [THEN],
         [field('PATH', 'text', '音频', ''), field('LOOP', 'select', '循环', 'false', [('true', '循环'), ('false', '一次')]), field('SOURCE', 'actor', '来源对象', '0')]),
    node('get_position', '对象位置', 'actions', '读取对象当前的世界坐标（米）',
         [],
         [port('X', 'x', 'number'), port('Y', 'y', 'number'), port('Z', 'z', 'number')],
         [ACTOR]),
    node('pause_animation', '暂停/继续动画', 'actions', '冻结或恢复对象的动画播放',
         [EXEC, port("PAUSED", "暂停", "boolean", "true")], [THEN], [ACTOR]),
    node('stop_animation', '停止动画', 'actions', '停止播放并回到绑定姿态',
         [EXEC],
         [THEN],
         [ACTOR]),
    node('set_animation_speed', '设置动画速度', 'actions', '0 冻结，1 正常，2 两倍速',
         [EXEC, port('SPEED', '速度', 'number', 1)],
         [THEN],
         [ACTOR]),
    node('set_animation_loop', '设置动画循环', 'actions', '关闭循环后播完会触发「当动画结束」',
         [EXEC, port("LOOP", "循环", "boolean", "true")], [THEN], [ACTOR]),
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


def _plugin_port(key, label, typ, objects, *, input_port=False):
    if typ in objects:
        return dict(port(key, label, "any"), objectType=typ)
    if typ in SCALARS:
        kind = _PORT_TYPES[SCALARS[typ]]
        return port(key, label, kind, _DEFAULT[kind] if input_port else None)
    return None


def _plugin_inputs(fn, objects, method=False):
    kinds = fn.__reflection__["parameter_types"]
    params = tuple(signature(fn).parameters)[int(method):]
    if len(params) != len(kinds):
        return None
    inputs = []
    for name, typ in zip(params, kinds):
        item = _plugin_port("arg_" + name, name, typ, objects, input_port=True)
        if item is None:
            return None
        inputs.append(item)
    return inputs


def _plugin_outputs(result, objects):
    if result == "void":
        return [THEN]
    if result in objects:
        return [THEN, dict(port("value", result, "any"), objectType=result)]
    if result in SCALARS:
        return [THEN, port("value", "结果", _PORT_TYPES[SCALARS[result]])]
    return None


def _plugin_value_nodes(owner, cls, objects):
    prefix = "plugin." + owner
    output = _plugin_port("value", owner, owner, objects)
    if cls.__reflection__["kind"] == "enum":
        names = list(cls.__members__)
        key = prefix + ".enum"
        select = choice("key", "枚举值", names)
        select["default"] = cls.__metadata__.get("default_key", names[0])
        item = node(key, owner, "actions", owner, [], [output], [select])
        yield key, None, dict(item, source="engine", plugin_value=owner, plugin_action="enum")
        return
    target = _plugin_port("target", owner, owner, objects)
    inputs = []
    for name in cls.__annotations__:
        typ = getattr(cls, name).__reflection__["type"]
        item = _plugin_port("arg_" + name, name, typ, objects, input_port=True)
        if item is None:
            return
        inputs.append(item)
    key = prefix + ".make"
    item = node(key, "构造 " + owner, "actions", owner, inputs, [output])
    yield key, None, dict(item, source="engine", plugin_value=owner, plugin_action="make")
    for name in cls.__annotations__:
        typ = getattr(cls, name).__reflection__["type"]
        key = prefix + ".get." + name
        item = node(key, "读取 " + owner + "." + name, "actions", owner, [target],
                    [_plugin_port("value", name, typ, objects)])
        yield key, None, dict(item, source="engine", plugin_value=owner, plugin_action="field", plugin_member=name)


def _plugin_type_nodes(path, factory, owner, inputs, objects):
    cls = signature(factory).return_annotation
    target = dict(port("target", owner, "any"), objectType=owner)

    def entry(action, name, args, outputs):
        key = f"plugin.{owner}.{action}" + (f".{name}" if name else "")
        title = {"create": "创建 ", "set": "设置 ", "get": "读取 ", "call": ""}[action]
        title += f"{owner}.{name}" if name else owner
        result = node(key, title, "actions", title, args, outputs)
        return key, path, dict(result, source="engine", plugin_function=path,
                               plugin_action=action, plugin_member=name)

    yield entry("create", "", [EXEC, *inputs], _plugin_outputs(owner, objects))
    for name, member in vars(cls).items():
        info = getattr(member, "__reflection__", {})
        if info.get("kind") == "property":
            output = _plugin_port("value", name, info["type"], objects)
            if output is None:
                continue
            yield entry("get", name, [target], [output])
            if info["writable"]:
                item = _plugin_port("value", name, info["type"], objects, input_port=True)
                yield entry("set", name, [EXEC, target, item], [THEN])
        elif info.get("kind") == "method":
            args = _plugin_inputs(member, objects, method=True)
            outputs = _plugin_outputs(info["return_type"], objects)
            if args is None or outputs is None:
                continue
            yield entry("call", name, [EXEC, target, *args], outputs)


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
            if path == "Actor.animation" and meta["type"] == "AnimationState":
                yield node("animation_state", "动画状态", "actions", "读取当前播放快照",
                           [], outputs(ANIMATION_OUTPUTS), fields)
                yield node("animation_clip", "动画片段", "actions", "按索引读取，越界返回空值",
                           numbers("index"), outputs([("count", "数量", "number"), ("id", "ID", "text"),
                           ("name", "名称", "text"), ("duration_seconds", "时长", "number")]), fields)
            if path == "Camera.pose" and meta["type"] == "Pose":
                axes = numbers("X", "Y", "Z", "FX", "FY", "FZ", "FOV")
                yield node("camera_pose", "相机姿态", "actions", "位置、前向及视场角", [], axes, fields)
                if writable and constructor("vec3"):
                    yield node("set_camera_pose", "设置相机姿态", "actions", "位置、前向及视场角",
                               [EXEC, *numbers("X", "Y", "Z", "FX", "FY"), port("FZ", "FZ", "number", 1),
                                port("FOV", "视场角", "number", 45)], [THEN], fields)
            if path == "Actor.rotation" and meta["type"] == "Rotation":
                yield node("get_rotation", "对象旋转", "actions", "弧度", [], numbers("pitch", "yaw", "roll"), fields)
            if path == "Actor.transform" and meta["type"] == "Transform":
                yield node("get_scale", "对象缩放", "actions", "读取缩放", [], numbers("X", "Y", "Z"), fields)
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

    def extensions():
        for entry in PYTHON_NODES:
            yield entry["type"], None, dict(entry, source="python")
        values = {}
        for path, cls in getattr(sdk, "__reflection__", {}).get("types", {}).items():
            meta = getattr(cls, "__metadata__", {})
            if meta.get("plugin") and meta.get("blueprint") and cls.__reflection__["kind"] in ("enum", "structure"):
                values[path] = cls
        objects = set(values)
        for path, cls in values.items():
            yield from _plugin_value_nodes(path, cls, objects)
        for fn in registry.functions.values():
            meta = getattr(fn, "__metadata__", {})
            if meta.get("plugin") and meta.get("blueprint") and meta.get("plugin_type"):
                objects.add(meta["plugin_type"])
        for path, fn in registry.functions.items():
            meta = getattr(fn, "__metadata__", {})
            if not meta.get("plugin") or not meta.get("blueprint"):
                continue
            info = fn.__reflection__
            result = info["return_type"]
            inputs = _plugin_inputs(fn, objects)
            if inputs is None:
                continue
            if meta.get("plugin_type") == result:
                yield from _plugin_type_nodes(path, fn, result, inputs, objects)
                continue
            outputs = _plugin_outputs(result, objects)
            if outputs is None:
                continue
            stateful = result in objects or any("objectType" in arg for arg in inputs)
            if result == "void" or stateful:
                inputs.insert(0, EXEC)
            else:
                outputs = outputs[1:]
            entry = node("plugin." + path, path, "actions", path, inputs, outputs)
            if stateful:
                entry["plugin_action"] = "function"
            yield entry["type"], path, dict(entry, source="engine", plugin_function=path)

    return registry.project("blueprint", extensions(), generate)


def current_catalog():
    # Reflection bindings can be replaced after startup. Snapshot once per
    # request so that every edge and expression sees the same signatures.
    return build_catalog(native.load())


def describe_catalog(entries):
    return {"nodes": [{k: v for k, v in entry.items() if k != "call"}
                      for entry in entries.values()], "start": "on_start"}


if __name__ == "__main__":
    print(json.dumps(describe_catalog(build_catalog(None))))
