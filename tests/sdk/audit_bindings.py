"""Compare the runtime SDK registry with both language bindings in the embedded test."""
import inspect

import CoronaEngine as ce


def audit(api, js):
    def check_call(fn, sig, method=False):
        meta = fn.__reflection__
        args = list(inspect.signature(fn).parameters.values())[int(method):]
        assert [(p.name, p.default is p.empty) for p in args] == [
            (p["name"], p["required"]) for p in sig["parameters"]], fn
        assert list(meta["parameter_types"]) == [p["type"] for p in sig["parameters"]], fn
        assert meta["return_type"] == sig["returnType"], fn

    index = ce.__reflection__["functions"]
    assert index.keys() == api["functions"].keys()
    for name, sig in api["functions"].items():
        value = ce
        for part in name.split("."):
            value = getattr(value, part)
        assert value is index[name]
        check_call(value, sig)
    for name, row in api["types"].items():
        cls = getattr(ce, name)
        if factory := cls.__metadata__.get("constructor"):
            assert inspect.signature(cls) == inspect.signature(index[factory]), name
            assert type(cls()) is cls, name
        for key, bits in row.get("values", {}).items():
            assert cls[key].value % (1 << 64) == bits, (name, key)
        for key, sig in row.get("methods", {}).items():
            check_call(getattr(cls, key), sig, True)
        for key, typ in row.get("fields", {}).items():
            assert getattr(cls, key).__reflection__["type"] == typ, (name, key)
        for key, prop in row.get("properties", {}).items():
            meta = getattr(cls, key).__reflection__
            assert all(meta[k] == v for k, v in prop.items()), (name, key)
    for name, sig in js["functions"].items():
        assert api["functions"][name] == sig, name
    for name, obj in js["types"].items():
        for group in ("properties", "methods"):
            cls = getattr(ce, name)
            expected = {key for key in api["types"][name].get(group, {})
                        if getattr(cls, key).__metadata__.get("editor", True)}
            assert expected == obj[group].keys(), (name, group, expected ^ obj[group].keys())
            for key, sig in obj[group].items():
                assert api["types"][name][group][key] == sig, (name, key)
    for name, fields in js["structures"].items():
        assert api["types"][name].get("fields", {}) == fields, name
    for name, values in js["enums"].items():
        assert sorted(k.lower() for k in api["types"][name]["values"]) == sorted(values), name

    # A change in SDK names or signatures must not silently orphan saved graphs.
    from blueprint import catalog as blueprint_catalog
    catalog = blueprint_catalog.build_catalog(ce)
    missing = {n["type"] for n in blueprint_catalog.SDK_ADAPTERS} - catalog.keys()
    assert not missing, missing
    assert "sdk.input.take" not in catalog
    assert "sdk.Actor.set_foot_plant" in catalog
    assert "sdk.get.Scene.actor_count" in catalog

    from mcp_server import tools
    registered = {tool.__name__: tool for tool in tools.registered_tools()}
    assert {"actor_set_visible", "actor_play_animation", "actor_set_foot_plant",
            "scene_stop_sound", "scene_get_actor_count", "blueprint_catalog"} <= registered.keys()
    assert "input_take" not in registered
    assert "actor_get_model_path" not in registered
    assert inspect.signature(registered["actor_play_animation"]).parameters["blend_seconds"].default == 0.2
    assert set(tools._extensions) <= registered.keys(), tools._extensions.keys() - registered.keys()
    scene = ce.engine.scenes()[0]
    assert registered["scene_get_actor_count"](scene.id) == scene.actor_count
    assert {"ui_get_schema", "ui_create_widget", "ui_update_widget", "ui_delete_widget",
            "ui_render"} <= registered.keys()
    assert registered["ui_get_schema"]()["format"] == "corona.ui/1"
    print("Registered MCP tools:", len(registered), flush=True)
