"""Blueprint graph → Python module.

The generator lives next to the runtime it targets: the editor sends a graph and never
generated source, so the canvas cannot drift from the `ctx` API the game runtime exposes.
The editor and compiler use the same reflected catalog.
"""
from __future__ import annotations

import json
import math

import blueprint_catalog

INDENT = "    "
EVENT_NODE_KIND = blueprint_catalog.EVENT_NODE_KIND
EVENT_KINDS = tuple(EVENT_NODE_KIND.values())

_ARITHMETIC = {"ADD": "+", "SUB": "-", "MUL": "*", "DIV": "/", "MOD": "%", "POW": "**"}
_COMPARISON = {"EQ": "==", "NEQ": "!=", "LT": "<", "LTE": "<=", "GT": ">", "GTE": ">="}
_ROUND_FUNCTION = {
    "FLOOR": "math.floor",
    "ROUND": "round",
    "CEIL": "math.ceil",
    "ABS": "abs",
    "SQRT": "math.sqrt",
}


# ---------------------------------------------------------------------------
# Python literals
# ---------------------------------------------------------------------------


def py_number(value, fallback=0):
    number = None
    if isinstance(value, bool):
        number = None
    elif isinstance(value, (int, float)):
        number = float(value)
    elif isinstance(value, str):
        try:
            number = float(value)
        except ValueError:
            number = None
    if number is None or not math.isfinite(number):
        number = float(fallback)
    if number.is_integer():
        return str(int(number))
    return f"{number:.15g}"


def py_string(value):
    text = "" if value is None else str(value)
    return json.dumps(text, ensure_ascii=False)


def py_bool(value):
    if isinstance(value, bool):
        return "True" if value else "False"
    if isinstance(value, (int, float)):
        return "True" if value else "False"
    return "True" if str(value or "").strip().lower() == "true" else "False"


def _py_variable(value):
    if isinstance(value, bool):
        return "True" if value else "False"
    if isinstance(value, (int, float)):
        return py_number(value)
    return py_string(value)


def _literal_for_type(value, variable_type):
    if variable_type == "number":
        return py_number(value, 0)
    if variable_type == "bool":
        return py_bool(value)
    return py_string(value)


def _literal_for_port(port, value):
    if port is None:
        return "None"
    kind = port.get("type")
    if kind == "number":
        return py_number(port.get("default") if value is None else value, 0)
    if kind == "boolean":
        return py_bool(port.get("default") if value is None else value)
    if kind in ("text", "any"):
        return py_string(port.get("default") if value is None else value)
    return "None"


class _Generator:
    def __init__(self, graph, variables, blueprint_id, blueprint_name):
        self.catalog = blueprint_catalog.current_catalog()
        self.graph = graph if isinstance(graph, dict) else {}
        self.variables = [item for item in (variables or ()) if isinstance(item, dict)]
        self._prefix = "_bp_"
        while any(str(v.get("name")).startswith(self._prefix) for v in self.variables):
            self._prefix += "_"
        self.blueprint_id = blueprint_id
        self.blueprint_name = blueprint_name
        self.nodes = {}
        for node in self.graph.get("nodes") or ():
            if isinstance(node, dict) and isinstance(node.get("id"), str):
                self.nodes[node["id"]] = node
        self.edges = [edge for edge in (self.graph.get("edges") or ()) if isinstance(edge, dict)]
        self.diagnostics = []
        self.exec_out = {}
        self.data_edges = {}
        self.flags = {"math": False, "random": False}
        self.reported = set()
        self.lines = []  # (text, node_id or None)
        self._inspect()
        self._index_edges()

    # ---- diagnostics ---------------------------------------------------
    def diag(self, severity, message, node_id=None):
        self.diagnostics.append({"severity": severity, "message": message, "node_id": node_id})

    def report_once(self, key, severity, message, node_id):
        if key in self.reported:
            return
        self.reported.add(key)
        self.diag(severity, message, node_id)

    # ---- structure -----------------------------------------------------
    def _inspect(self):
        reachable = self._reachable_from_events()
        event_count = 0
        for node in self.nodes.values():
            definition = self.catalog.get(node.get("type"))
            if definition is None:
                self.diag("error", f"未知的节点类型「{node.get('type')}」", node.get("id"))
                continue
            if definition.get("category") == "events":
                event_count += 1
                continue
            if (any(port.get("type") == "exec" for port in definition.get("inputs") or ())
                    and node.get("id") not in reachable):
                self.diag("warning", f"「{definition.get('label')}」没有接在事件执行流上，不会运行",
                          node.get("id"))
            name = node.get("fields", {}).get("VAR")
            declared = {item.get("name") for item in self.variables}
            if isinstance(name, str) and name and name not in declared:
                self.diag("error", f"「{definition.get('label')}」引用的变量「{name}」未声明",
                          node.get("id"))
        if event_count == 0:
            self.diagnostics.insert(
                0, {"severity": "error",
                    "message": "缺少事件节点：蓝图至少需要一个「当…」节点才会运行",
                    "node_id": None})

    def _reachable_from_events(self):
        outgoing = {}
        for edge in self.edges:
            source = self.nodes.get(edge.get("source"))
            if source is None:
                continue
            port = self.node_port(source.get("type"), edge.get("sourcePort"), "output")
            if port is None or port.get("type") != "exec":
                continue
            outgoing.setdefault(source["id"], []).append(edge.get("target"))
        seen = set()
        queue = []
        for node in self.nodes.values():
            definition = self.catalog.get(node.get("type"))
            if definition and definition.get("category") == "events":
                seen.add(node["id"])
                queue.append(node["id"])
        while queue:
            current = queue.pop(0)
            for target in outgoing.get(current, ()):
                if target in seen:
                    continue
                seen.add(target)
                queue.append(target)
        return seen

    def _index_edges(self):
        for edge in self.edges:
            source = self.nodes.get(edge.get("source"))
            target = self.nodes.get(edge.get("target"))
            if source is None or target is None:
                self.diag("error", "连线引用了不存在的节点")
                continue
            port = self.node_port(source.get("type"), edge.get("sourcePort"), "output")
            dest = self.node_port(target.get("type"), edge.get("targetPort"), "input")
            if port is None or dest is None:
                self.diag("error", "连线引用的端口已不存在，请检查节点接口", target["id"])
                continue
            kinds = {port["type"], dest["type"]}
            if len(kinds) > 1 and ("exec" in kinds or "any" not in kinds):
                self.diag("error", "连线两端的端口类型不匹配", target["id"])
                continue
            if port.get("type") == "exec":
                key = f'{edge.get("source")}:{edge.get("sourcePort")}'
                if key in self.exec_out:
                    self.diag("error", "执行输出只能接一条线；多余的连线不会编译", edge.get("source"))
                else:
                    self.exec_out[key] = edge
            else:
                self.data_edges[f'{edge.get("target")}:{edge.get("targetPort")}'] = edge

    def next_of(self, node_id, port):
        edge = self.exec_out.get(f"{node_id}:{port}")
        return edge.get("target") if edge else None

    def node_port(self, node_type, port_id, direction):
        definition = self.catalog.get(node_type)
        if definition is None:
            return None
        key = "inputs" if direction == "input" else "outputs"
        for port in definition.get(key) or ():
            if port.get("id") == port_id:
                return port
        return None

    def _fallback_for_output(self, node, port_id):
        port = self.node_port(node.get("type"), port_id, "output")
        kind = port.get("type") if port else None
        if kind == "number":
            return "0"
        if kind == "boolean":
            return "False"
        if kind == "text":
            return '""'
        return "None"

    # ---- expressions ---------------------------------------------------
    def input_expr(self, node, port_id, ancestors):
        port = self.node_port(node.get("type"), port_id, "input")
        edge = self.data_edges.get(f'{node.get("id")}:{port_id}')
        fields = node.get("fields") or {}
        if edge is None:
            return _literal_for_port(port, fields.get(port_id))
        source = self.nodes.get(edge.get("source"))
        if source is None:
            return _literal_for_port(port, fields.get(port_id))
        if source.get("id") in ancestors:
            self.report_once(f'cycle:{node.get("id")}:{port_id}', "error",
                             "数据连线成环，已按默认值生成", node.get("id"))
            return _literal_for_port(port, None)
        return self.output_expr(source, edge.get("sourcePort"), ancestors)

    def output_expr(self, node, port_id, ancestors):
        definition = self.catalog.get(node.get("type"))
        if definition is None:
            return self._fallback_for_output(node, port_id)
        stack = set(ancestors)
        stack.add(node.get("id"))
        fields = node.get("fields") or {}

        def read(port):
            return self.input_expr(node, port, stack)

        node_type = node.get("type")
        if node_type.startswith("sdk.get."):
            owner, prop = definition["member"].split(".")
            if owner == "Scene":
                return f"ctx.scene.{prop}"
            lookup = (f'ctx.actor({py_string(fields.get("ACTOR"))})' if owner == "Actor"
                      else f'ctx.camera({py_number(fields.get("CAMERA_INDEX"))})')
            fallback = self._fallback_for_output(node, port_id)
            return (f"({self._prefix}source.{prop} if "
                    f"({self._prefix}source := {lookup}) is not None else {fallback})")
        if node_type == "number":
            return py_number(fields.get("NUM"), 0)
        if node_type == "arithmetic":
            operator = _ARITHMETIC.get(str(fields.get("OP", "ADD")), "+")
            return f"({read('A')}) {operator} ({read('B')})"
        if node_type == "math_round":
            function = _ROUND_FUNCTION.get(str(fields.get("OP", "FLOOR")), "math.floor")
            if function.startswith("math."):
                self.flags["math"] = True
            return f"{function}({read('NUM')})"
        if node_type == "random_int":
            self.flags["random"] = True
            return f"random.randint(int({read('MIN')}), int({read('MAX')}))"
        if node_type == "random_float":
            self.flags["random"] = True
            return f"random.uniform({read('MIN')}, {read('MAX')})"
        if node_type == "compare":
            operator = _COMPARISON.get(str(fields.get("OP", "EQ")), "==")
            return f"({read('A')}) {operator} ({read('B')})"
        if node_type == "logic_op":
            operator = "or" if str(fields.get("OP", "AND")) == "OR" else "and"
            return f"({read('A')}) {operator} ({read('B')})"
        if node_type == "not":
            return f"(not ({read('A')}))"
        if node_type == "bool":
            return py_bool(fields.get("BOOL"))
        if node_type == "text":
            return py_string(fields.get("TEXT"))
        if node_type == "join":
            return f"({read('A')}) + ({read('B')})"
        if node_type == "length":
            return f"len({read('TEXT')})"
        if node_type == "contains":
            return f"({read('PART')}) in ({read('TEXT')})"
        if node_type == "get_var":
            name = fields.get("VAR")
            if not isinstance(name, str) or not name:
                self.report_once(f'var:{node.get("id")}', "error",
                                 f"「{definition.get('label')}」还没有选择变量", node.get("id"))
                return self._fallback_for_output(node, port_id)
            return name
        if node_type == "get_position":
            actor = str(fields.get("ACTOR", "0"))
            if actor == "0":
                self.report_once(f'position:{node.get("id")}', "warning",
                                 f"「{definition.get('label')}」还没有选择对象（当前是占位值 0）",
                                 node.get("id"))
                return self._fallback_for_output(node, port_id)
            axis = {"Y": "y", "Z": "z"}.get(port_id, "x")
            return (f"({self._prefix}source.position.{axis} if "
                    f"({self._prefix}source := ctx.actor({py_string(actor)})) is not None else 0.0)")
        self.report_once(f'not-a-value:{node.get("id")}', "error",
                         f"「{definition.get('label')}」没有可作为数据输出的值", node.get("id"))
        return self._fallback_for_output(node, port_id)

    # ---- statements ----------------------------------------------------
    def push(self, text="", node_id=None):
        self.lines.append((text, node_id))

    def emit_action(self, node, indent):
        pad = INDENT * indent
        definition = self.catalog.get(node.get("type"))
        if definition is None:
            self.diag("error", f"未知的节点类型「{node.get('type')}」", node.get("id"))
            return
        fields = node.get("fields") or {}

        def read(port):
            return self.input_expr(node, port, {node.get("id")})

        def actor():
            value = fields.get("ACTOR")
            if value is None or str(value) == "0":
                self.report_once(f'actor:{node.get("id")}', "warning",
                                 f"「{definition.get('label')}」还没有选择对象（当前是占位值 0）",
                                 node.get("id"))
                return '""'
            return py_string(str(value))

        node_type = node.get("type")
        node_id = node.get("id")

        def emit(statement):
            self.push(pad + statement, node_id)

        def vector(x, y, z):
            return f"ctx.sdk.vec3({read(x)}, {read(y)}, {read(z)})"

        if "call" in definition or node_type.startswith("sdk.set."):
            owner, member = definition["member"].split(".")
            target = "ctx.scene"
            if owner != "Scene":
                target = self._prefix + owner.lower()
                lookup = (f"ctx.actor({actor()})" if owner == "Actor"
                          else f'ctx.camera({py_number(fields.get("CAMERA_INDEX"))})')
                emit(f"{target} = {lookup}")
                emit(f"if {target} is not None:")
                pad += INDENT
            if "call" in definition:
                fixed = {f["id"]: f for f in definition.get("fields", [])}
                args = []
                for key, keyword in definition["call"]:
                    if key in fixed:
                        literal = py_bool if fixed[key]["kind"] == "select" else py_string
                        value = literal(fields.get(key, fixed[key]["default"]))
                    else:
                        value = read(key)
                    args.append(f"{keyword}={value}" if keyword else value)
                emit(f"{target}.{member}({', '.join(args)})")
            else:
                emit(f'{target}.{member} = {read("value")}')
        elif node_type in {"move_actor", "set_position", "set_rotation", "set_scale", "set_visible"}:
            emit(f"{self._prefix}actor = ctx.actor({actor()})")
            emit(f"if {self._prefix}actor is not None:")
            pad += "    "
            if node_type == "move_actor":
                emit(f"{self._prefix}pos = {self._prefix}actor.position")
                emit(f'{self._prefix}actor.position = ctx.sdk.vec3({self._prefix}pos.x + ({read("DX")}), '
                     f'{self._prefix}pos.y + ({read("DY")}), {self._prefix}pos.z + ({read("DZ")}))')
            elif node_type == "set_position":
                emit(f'{self._prefix}actor.position = ' + vector("X", "Y", "Z"))
            elif node_type == "set_rotation":
                emit(f'{self._prefix}actor.rotation = ctx.sdk.rotation({read("PITCH")}, {read("YAW")}, {read("ROLL")})')
            elif node_type == "set_scale":
                emit(f"{self._prefix}transform = {self._prefix}actor.transform")
                emit(f"{self._prefix}transform.scale = " + vector("SX", "SY", "SZ"))
                emit(f"{self._prefix}actor.transform = {self._prefix}transform")
            elif node_type == "set_visible":
                emit(f'{self._prefix}actor.visible = {py_bool(fields.get("VISIBLE"))}')
        elif node_type == "create_actor":
            emit(f"{self._prefix}desc = ctx.sdk.actor_desc()")
            emit(f'{self._prefix}desc.name = {py_string(fields.get("MODEL"))}')
            emit(f"{self._prefix}geometry = ctx.sdk.geometry_desc()")
            emit(f"{self._prefix}geometry.model = {self._prefix}desc.name")
            emit(f"{self._prefix}desc.geometry = {self._prefix}geometry")
            emit(f"{self._prefix}desc.transform = ctx.sdk.transform(position=" + vector("X", "Y", "Z") + ")")
            emit(f"ctx.scene.create_actor(desc={self._prefix}desc)")
        elif node_type == "play_sound":
            source = str(fields.get("SOURCE") or "")
            spatial = source and source != "0"
            if spatial:
                emit(f"{self._prefix}source_actor = ctx.actor({py_string(source)})")
                emit(f"if {self._prefix}source_actor is not None:")
                pad += "    "
            emit(f"{self._prefix}sound = ctx.sdk.sound_desc()")
            emit(f'{self._prefix}sound.path = {py_string(fields.get("PATH", ""))}')
            emit(f'{self._prefix}sound.loop = {py_bool(fields.get("LOOP"))}')
            emit(f'{self._prefix}sound.volume = {read("VOLUME")}')
            emit(f"ctx.scene.play_sound({self._prefix}sound, {self._prefix}source_actor.id)" if spatial
                 else f"ctx.scene.play_sound({self._prefix}sound)")
        elif node_type == "log":
            self.push(f'{pad}ctx.log({read("TEXT")})', node_id)
        elif node_type == "win":
            self.push(f"{pad}ctx.win()", node_id)
        elif node_type == "lose":
            self.push(f"{pad}ctx.lose()", node_id)
        elif node_type == "set_hud":
            self.push(f'{pad}ctx.set_hud({read("SLOT")}, {read("TEXT")})', node_id)
        elif node_type == "broadcast":
            self.push(f'{pad}ctx.broadcast({read("MESSAGE")})', node_id)
        elif node_type == "wait":
            self.push(f'{pad}yield from ctx.wait({read("SECONDS")})', node_id)
        elif node_type == "set_var":
            name = self._variable_name(node, definition)
            if name is None:
                return
            declared = next((item for item in self.variables if item.get("name") == name), None)
            connected = f'{node_id}:VALUE' in self.data_edges
            value = read("VALUE") if connected else _literal_for_type(
                fields.get("VALUE"), declared.get("type") if declared else None)
            self.push(f"{pad}{name} = {value}", node_id)
        elif node_type == "change_var":
            name = self._variable_name(node, definition)
            if name is None:
                return
            operator = str(fields.get("OP", "ADD"))
            sign = "-" if operator == "SUB" else "*" if operator == "MUL" else "+"
            self.push(f"{pad}{name} = {name} {sign} ({read('VALUE')})", node_id)
        else:
            self.diag("error", f"「{definition.get('label')}」不能直接执行", node_id)

    def _variable_name(self, node, definition):
        value = (node.get("fields") or {}).get("VAR")
        if not isinstance(value, str) or not value:
            self.diag("error", f"「{definition.get('label')}」还没有选择变量", node.get("id"))
            return None
        return value

    def collect_written_variables(self, start_id):
        written = set()
        if not start_id:
            return written
        seen = set()
        stack = [start_id]
        while stack:
            current_id = stack.pop()
            if current_id in seen:
                continue
            seen.add(current_id)
            current = self.nodes.get(current_id)
            if current is None:
                continue
            name = (current.get("fields") or {}).get("VAR")
            if current.get("type") in ("set_var", "change_var") and isinstance(name, str) and name:
                written.add(name)
            for candidate in self.edges:
                if candidate.get("source") != current_id:
                    continue
                port = self.node_port(current.get("type"), candidate.get("sourcePort"), "output")
                if port is not None and port.get("type") == "exec":
                    stack.append(candidate.get("target"))
        return written

    def emit_chain(self, start_id, indent, inside_loop, ancestors):
        pad = INDENT * indent
        seen = set()
        emitted = 0
        current_id = start_id
        while current_id is not None:
            if current_id in seen or current_id in ancestors:
                self.diag("error", "执行流成环，已停止展开", current_id)
                break
            seen.add(current_id)
            node = self.nodes.get(current_id)
            if node is None:
                break
            definition = self.catalog.get(node.get("type"))
            if definition is None:
                self.diag("error", f"未知的节点类型「{node.get('type')}」", node.get("id"))
                break
            if definition.get("category") == "events":
                self.diag("error", "事件节点不能接在其它节点的执行流后面", node.get("id"))
                break

            def read(port):
                return self.input_expr(node, port, {node.get("id")})

            chain_ancestors = set(ancestors) | seen
            node_type = node.get("type")
            node_id = node.get("id")
            if node_type == "branch":
                self.push(f"{pad}if {read('COND')}:", node_id)
                emitted += 1
                then_id = self.next_of(node_id, "then")
                then_lines = self.emit_chain(then_id, indent + 1, inside_loop, chain_ancestors) if then_id else 0
                if then_lines == 0:
                    self.push(f"{pad}{INDENT}pass")
                else_id = self.next_of(node_id, "else")
                if else_id:
                    self.push(f"{pad}else:")
                    else_lines = self.emit_chain(else_id, indent + 1, inside_loop, chain_ancestors)
                    if else_lines == 0:
                        self.push(f"{pad}{INDENT}pass")
                return emitted
            if node_type == "repeat":
                self.push(f"{pad}for _ in range(int({read('TIMES')})):", node_id)
                emitted += 1
                body_id = self.next_of(node_id, "body")
                body_lines = self.emit_chain(body_id, indent + 1, True, chain_ancestors) if body_id else 0
                if body_lines == 0:
                    self.push(f"{pad}{INDENT}pass")
                current_id = self.next_of(node_id, "done")
                continue
            if node_type == "while":
                self.push(f"{pad}while {read('COND')}:", node_id)
                emitted += 1
                body_id = self.next_of(node_id, "body")
                body_lines = self.emit_chain(body_id, indent + 1, True, chain_ancestors) if body_id else 0
                if body_lines == 0:
                    self.push(f"{pad}{INDENT}pass")
                current_id = self.next_of(node_id, "done")
                continue
            if node_type == "break":
                if not inside_loop:
                    self.diag("error", "「跳出循环」只能放在循环体里", node_id)
                    return emitted
                self.push(f"{pad}break", node_id)
                emitted += 1
                return emitted

            before = len(self.lines)
            self.emit_action(node, indent)
            if len(self.lines) > before:
                emitted += 1
            current_id = self.next_of(node_id, "then")
        return emitted

    # ---- module --------------------------------------------------------
    def compile(self):
        event_nodes = [node for node in self.nodes.values() if node.get("type") in EVENT_NODE_KIND]
        if self.variables:
            self.push("# ---- 变量 ---------------------------------------------------------------")
            for variable in self.variables:
                self.push(f"{variable.get('name')} = {_py_variable(variable.get('value'))}")
            self.push("")
        if event_nodes:
            self.push("# ---- 事件处理 -----------------------------------------------------------")

        handler_names = {kind: [] for kind in EVENT_KINDS}
        counters = {kind: 0 for kind in EVENT_KINDS}
        emitted_handlers = 0
        for node in event_nodes:
            kind = EVENT_NODE_KIND[node.get("type")]
            definition = self.catalog.get(node.get("type"))
            counters[kind] += 1
            name = f"{kind}_{counters[kind]}"
            handler_names[kind].append(name)

            if kind == "tick":
                signature = "(ctx, dt)"
            elif kind in ("key_down", "key_up", "interact", "message",
                          "mouse_down", "mouse_up", "animation_end", "asset_ready",
                          "trigger_enter", "trigger_exit"):
                signature = "(ctx, event)"
            else:
                signature = "(ctx)"
            start_id = self.next_of(node.get("id"), "then")
            written = self.collect_written_variables(start_id)
            if emitted_handlers > 0:
                self.push("")
            self.push(f"# @node {node.get('id')} {definition.get('label')}")
            self.push(f"def {name}{signature}:")
            if written:
                self.push(f"{INDENT}global {', '.join(sorted(written))}")

            prefix = 0
            fields = node.get("fields") or {}
            if kind in ("key_down", "key_up"):
                key = fields.get("KEY", "")
                self.push(f"{INDENT}if event.get(\"code\") != {py_string(key)}:")
                self.push(f"{INDENT}{INDENT}return")
                prefix = 2
            elif kind == "message":
                message = fields.get("MESSAGE", "")
                self.push(f"{INDENT}if event.get(\"message\") != {py_string(message)}:")
                self.push(f"{INDENT}{INDENT}return")
                prefix = 2
            elif kind in ("mouse_down", "mouse_up"):
                button = fields.get("BUTTON", "left")
                self.push(f"{INDENT}if event.get(\"button\") != {py_string(button)}:")
                self.push(f"{INDENT}{INDENT}return")
                prefix = 2
            elif kind in ("animation_end", "asset_ready", "trigger_enter", "trigger_exit"):
                actor = fields.get("ACTOR")
                if actor not in (None, "", "0"):
                    self.push(f"{INDENT}if event.get(\"target\") != {py_string(str(actor))}:")
                    self.push(f"{INDENT}{INDENT}return")
                    prefix = 2

            body_lines = self.emit_chain(start_id, 1, False, set()) if start_id else 0
            if body_lines == 0 and prefix == 0:
                self.push(f"{INDENT}pass")
            emitted_handlers += 1

        self.push("")
        self.push("HANDLERS = {")
        for kind in EVENT_KINDS:
            self.push(f'    "{kind}": [{", ".join(handler_names[kind])}],')
        self.push("}")

        imports = []
        if self.flags["math"]:
            imports.append("import math")
        if self.flags["random"]:
            imports.append("import random")
        import_block = imports + [""] if imports else []

        header_line_count = 8 + len(import_block)
        line_map = {}
        for index, (_, node_id) in enumerate(self.lines):
            if node_id:
                line_map[header_line_count + index + 1] = node_id
        map_entries = ", ".join(
            f"{line}: {json.dumps(node_id, ensure_ascii=False)}"
            for line, node_id in line_map.items()
        )
        header = [
            "# Generated by the Corona editor blueprint compiler (v3).",
            f"# Blueprint: {self.blueprint_name} · {self.blueprint_id}",
            "# 在编辑器里改图；保存会重写本文件，手改内容会被覆盖。",
            "",
            f"__blueprint_id__ = {py_string(self.blueprint_id)}",
            f"__blueprint_name__ = {py_string(self.blueprint_name)}",
            f"__line_map__ = {{{map_entries}}}",
            "",
            *import_block,
        ]
        source = "\n".join(header + [text for text, _ in self.lines]) + "\n"
        has_error = any(item["severity"] == "error" for item in self.diagnostics)
        return {
            "source": source,
            "line_map": line_map,
            "diagnostics": self.diagnostics,
            "ok": not has_error,
            "handler_count": sum(len(names) for names in handler_names.values()),
        }


def compile_graph(graph, variables=None, *, blueprint_id, blueprint_name):
    """Compile one blueprint graph into a module plus its diagnostics."""
    return _Generator(graph, variables or (), blueprint_id, blueprint_name).compile()
