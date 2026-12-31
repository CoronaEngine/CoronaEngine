#include <CoronaEngineC.h>

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

static const reflection_function* find(const reflection_snapshot* view, const char* name) {
    for (size_t i = 0; i < view->function_count; ++i)
        if (!strcmp(view->functions[i].name, name)) return &view->functions[i];
    for (size_t i = 0; i < view->type_count; ++i) {
        const reflection_type* type = &view->types[i];
        for (size_t j = 0; j < type->method_count; ++j)
            if (!strcmp(type->methods[j].name, name)) return &type->methods[j];
    }
    return NULL;
}

int main(void) {
    const engine_api* engine = get_engine_api(ABI_VERSION);
    CHECK(!get_engine_api(ABI_VERSION - 1) && engine && engine->header.version == ABI_VERSION);
    CHECK(engine->header.size >= sizeof(*engine));
    const reflection_api* api = engine->reflection;
    CHECK(api && api->header.size >= sizeof(*api) && api->header.version == ABI_VERSION);
    engine_desc desc = {0};
    engine->desc_default(&desc, sizeof(desc));
    desc.systems = SYSTEM_GEOMETRY | SYSTEM_MECHANICS;
    CHECK(engine->initialize(&desc) == ABI_OK && engine->initialized());
    const reflection_snapshot* view = NULL;
    CHECK(api->acquire_snapshot(&view) == ABI_OK);
    CHECK(!find(view, "engine.flush"));
    const reflection_function* create = find(view, "engine.create_scene");
    const reflection_function* destroy = find(view, "Scene.destroy");
    const reflection_function* add = find(view, "Scene.create_actor");
    const reflection_function* remove_actor = find(view, "Actor.destroy");
    CHECK(create && destroy && add && remove_actor);
    const reflection_result* result = NULL;
    CHECK(create->invoke(create, 0, NULL, 0, &result) == ABI_OK);
    uint64_t scene = 0, actor = 0;
    CHECK(result->value.type == VALUE_OBJECT && api->retain(result->value.handle, &scene) == ABI_OK);
    api->release_result(result);
    CHECK(add->invoke(add, scene, NULL, 0, &result) == ABI_OK);
    CHECK(result->value.type == VALUE_OBJECT && api->retain(result->value.handle, &actor) == ABI_OK);
    api->release_result(result);
    CHECK(engine->tick(0.0) == ABI_OK);
    CHECK(remove_actor->invoke(remove_actor, actor, NULL, 0, &result) == ABI_OK);
    api->release_result(result);
    CHECK(api->release(actor) == ABI_OK);
    CHECK(destroy->invoke(destroy, scene, NULL, 0, &result) == ABI_OK);
    api->release_result(result);
    CHECK(api->release(scene) == ABI_OK);
    engine->request_exit();
    CHECK(engine->should_exit());
    CHECK(engine->shutdown() == ABI_OK);
    CHECK(create->invoke(create, 0, NULL, 0, &result) == ABI_NOT_FOUND);
    api->release_snapshot(view);
    CHECK(result && result->error);
    api->release_result(result);
    return 0;
}
