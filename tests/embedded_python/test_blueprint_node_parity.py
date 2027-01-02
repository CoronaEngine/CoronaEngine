"""The public catalog and generated calls must follow the live SDK."""
import json
from types import SimpleNamespace

import blueprint_sdk
from blueprint import catalog as blueprint_catalog
from blueprint import codegen as blueprint_codegen
from blueprint import service as blueprint_service  # noqa: F401
from shared import signals


def catalog():
    payload = json.loads(json.dumps(signals.dispatch("blueprint.catalog", {})))
    nodes = {n["type"]: n for n in payload["nodes"]}
    assert payload["start"] in nodes
    assert len(nodes) == len(payload["nodes"])
    assert all("call" not in n for n in nodes.values())
    return nodes


def test_python_only_without_sdk(monkeypatch):
    monkeypatch.setattr(blueprint_catalog.native, "load", lambda: None)
    nodes = catalog()
    assert {n["source"] for n in nodes.values()} == {"python"}
    assert {t for t, n in nodes.items() if n["category"] == "events"} == set(blueprint_codegen.EVENT_NODE_KIND)
    assert "play_animation" not in nodes


def test_legacy_adapters_require_matching_members(monkeypatch):
    blueprint_sdk.install(monkeypatch)
    nodes = catalog()
    for adapter in blueprint_catalog.SDK_ADAPTERS:
        assert nodes[adapter["type"]]["source"] == "engine"
    monkeypatch.setattr(blueprint_sdk.Actor.play_animation, "__reflection__", {
        "kind": "method", "owner": "Actor", "parameter_types": ("bool", "double"), "return_type": "void"})
    monkeypatch.delitem(blueprint_sdk.SDK.__reflection__["functions"], "vec3")
    assert {"play_animation", "set_position", "create_actor"}.isdisjoint(catalog())


def test_reflection_drives_ports_code_and_removal(monkeypatch):
    class Scene:
        count = SimpleNamespace(__reflection__=dict(kind="property", owner="Scene", type="int32", writable=False))
        enabled = SimpleNamespace(__reflection__=dict(kind="property", owner="Scene", type="bool", writable=True))

        @blueprint_sdk.method("Scene", "int32", "string", "bool")
        def notify(self, amount, label="hello", *, repeat=True):
            self.received = (amount, label, repeat)

        @blueprint_sdk.method("Scene", "Vec3")
        def complex_type(self, pos): ...

        @blueprint_sdk.method("Scene")
        def hidden(self): ...

        hidden.__metadata__ = {"editor": False}

        def unreflected(self): ...

    monkeypatch.setattr(blueprint_catalog.native, "load", lambda: SimpleNamespace(Scene=Scene))
    nodes = catalog()
    assert {t for t, n in nodes.items() if n["source"] == "engine"} == {
        "sdk.get.Scene.count", "sdk.get.Scene.enabled", "sdk.set.Scene.enabled", "sdk.Scene.notify"}
    inputs = nodes["sdk.Scene.notify"]["inputs"][1:]
    assert [(p["id"], p["type"], p["default"]) for p in inputs] == [
        ("arg_amount", "number", 0), ("arg_label", "text", "hello"), ("arg_repeat", "boolean", "true")]
    graph = {
        "nodes": [{"id": "a", "type": "on_start"},
                  {"id": "b", "type": "sdk.Scene.notify", "member": "Scene.hidden"},
                  {"id": "c", "type": "sdk.get.Scene.count"},
                  {"id": "d", "type": "sdk.set.Scene.enabled", "fields": {"value": "true"}}],
        "edges": [{"source": "a", "sourcePort": "then", "target": "b", "targetPort": "exec"},
                  {"source": "c", "sourcePort": "value", "target": "b", "targetPort": "arg_amount"},
                  {"source": "b", "sourcePort": "then", "target": "d", "targetPort": "exec"}],
    }

    def compile_graph():
        return blueprint_codegen.compile_graph(graph, blueprint_id="test", blueprint_name="test")

    result = compile_graph()
    assert result["ok"], result["diagnostics"]
    namespace = {}
    exec(result["source"], namespace)
    scene = Scene()
    scene.count = 4
    namespace["HANDLERS"]["start"][0](SimpleNamespace(scene=scene))
    assert scene.received == (4, "hello", True)
    assert scene.enabled is True
    graph["edges"][1]["targetPort"] = "arg_removed"
    assert not compile_graph()["ok"]
    graph["edges"][1]["targetPort"] = "arg_amount"
    monkeypatch.delattr(Scene, "notify")
    assert "sdk.Scene.notify" not in catalog()
    assert not compile_graph()["ok"]


def test_plugin_functions_follow_registration(monkeypatch):
    received = []

    def twice(value):
        return value * 2

    def record(value):
        received.append(value)

    for fn, result in ((twice, "double"), (record, "void")):
        fn.__metadata__ = {"plugin": "calc", "blueprint": True}
        fn.__reflection__ = {"parameter_types": ("double",), "return_type": result}
    functions = {"calc.twice": twice, "calc.record": record}
    sdk = SimpleNamespace(__reflection__={"functions": functions})
    monkeypatch.setattr(blueprint_catalog.native, "load", lambda: sdk)
    graph = {
        "nodes": [{"id": "a", "type": "on_start"},
                  {"id": "b", "type": "plugin.calc.twice", "fields": {"arg_value": 21}},
                  {"id": "c", "type": "plugin.calc.record", "plugin_function": "calc.twice"}],
        "edges": [{"source": "a", "sourcePort": "then", "target": "c", "targetPort": "exec"},
                  {"source": "b", "sourcePort": "value", "target": "c", "targetPort": "arg_value"}],
    }
    result = blueprint_codegen.compile_graph(graph, blueprint_id="test", blueprint_name="test")
    assert result["ok"], result["diagnostics"]
    namespace = {}
    exec(result["source"], namespace)
    namespace["HANDLERS"]["start"][0](SimpleNamespace(sdk=sdk))
    assert received == [42]
    twice.__metadata__["blueprint"] = False
    assert "plugin.calc.twice" not in catalog()
    functions.clear()
    assert "plugin.calc.record" not in catalog()


def test_plugin_instances_have_typed_ports_and_single_execution(monkeypatch):
    calls = []

    class Property(property):
        __reflection__ = {"kind": "property", "type": "double", "writable": True}

    class Counter:
        def __init__(self, value):
            calls.append("create")
            self.value = value

        value = Property(lambda self: self._v, lambda self, v: setattr(self, "_v", v))

        def add(self, amount):
            calls.append("add")
            self.value += amount
            return self.value

    def create(value) -> Counter:
        return Counter(value)

    def record(a, b):
        calls.append((a, b))

    owner = "calc.Counter"
    create.__metadata__ = {"plugin": "calc", "blueprint": True, "plugin_type": owner}
    create.__reflection__ = {"parameter_types": ("double",), "return_type": owner}
    Counter.add.__reflection__ = {"kind": "method", "parameter_types": ("double",), "return_type": "double"}
    record.__metadata__ = {"plugin": "calc", "blueprint": True}
    record.__reflection__ = {"parameter_types": ("double", "double"), "return_type": "void"}
    functions = {"calc.create_Counter": create, "calc.record": record}
    sdk = SimpleNamespace(__reflection__={"functions": functions})
    monkeypatch.setattr(blueprint_catalog.native, "load", lambda: sdk)
    prefix = "plugin.calc.Counter."
    assert catalog()[prefix + "create"]["outputs"][1]["objectType"] == owner
    nodes = [
        {"id": "s", "type": "on_start"},
        {"id": "c", "type": prefix + "create"},
        {"id": "w", "type": prefix + "set.value", "fields": {"value": 40}},
        {"id": "m", "type": prefix + "call.add", "fields": {"arg_amount": 2}},
        {"id": "r", "type": prefix + "get.value"},
        {"id": "o", "type": "plugin.calc.record"},
    ]

    def edge(a, b, src="then", dst="exec"):
        return dict(source=a, target=b, sourcePort=src, targetPort=dst)

    edges = [edge("s", "c"), edge("c", "w"), edge("w", "m"), edge("m", "o"),
             *(edge("c", dst, "value", "target") for dst in "wmr"),
             edge("m", "o", "value", "arg_a"), edge("r", "o", "value", "arg_b")]

    def compile_graph():
        return blueprint_codegen.compile_graph(dict(nodes=nodes, edges=edges), blueprint_id="t", blueprint_name="t")

    result = compile_graph()
    assert result["ok"], result["diagnostics"]
    namespace = {}
    exec(result["source"], namespace)
    namespace["HANDLERS"]["start"][0](SimpleNamespace(sdk=sdk))
    assert calls == ["create", "add", (42, 42)]
    edges[4] = edge("m", "w", "value", "target")
    assert not compile_graph()["ok"]
    edges[4] = edge("c", "w", "value", "target")
    edges[0] = edge("s", "w")
    assert not compile_graph()["ok"]
    del functions["calc.create_Counter"]
    assert prefix + "create" not in catalog()
