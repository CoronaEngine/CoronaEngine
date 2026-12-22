#include <CoronaEngineC.h>

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

static const reflection_function* find(const reflection_snapshot* view, const char* name) {
    for (size_t i = 0; i < view->function_count; ++i)
        if (!strcmp(view->functions[i].name, name)) return &view->functions[i];
    return NULL;
}

int main(void) {
    const engine_api* engine = get_engine_api(ABI_VERSION);
    CHECK(!get_engine_api(3) && engine && engine->header.version == ABI_VERSION);
    CHECK(engine->header.size >= sizeof(*engine));
    const reflection_api* api = engine->reflection;
    CHECK(api && api->header.size >= sizeof(*api) && api->header.version == ABI_VERSION);
    engine_desc desc = {0};
    engine->desc_default(&desc, sizeof(desc));
    desc.systems = SYSTEM_GEOMETRY | SYSTEM_MECHANICS;
    CHECK(engine->initialize(&desc) == ABI_OK && engine->initialized());
    const reflection_snapshot* view = NULL;
    CHECK(api->acquire_snapshot(&view) == ABI_OK);
    const reflection_function* create = find(view, "scene.create");
    const reflection_function* destroy = find(view, "scene.destroy");
    const reflection_function* add = find(view, "actor.create");
    const reflection_function* remove_actor = find(view, "actor.destroy");
    CHECK(create && destroy && add && remove_actor);
    const reflection_result* result = NULL;
    CHECK(create->invoke(create, 0, NULL, 0, &result) == ABI_OK);
    CHECK(result->value.type == VALUE_INT && result->value.scalar.integer > 0);
    reflection_value args[2] = {0};
    args[0] = result->value;
    api->release_result(result);
    args[1].type = VALUE_MAP;
    CHECK(add->invoke(add, 0, args, 2, &result) == ABI_OK);
    CHECK(result->value.type == VALUE_INT && result->value.scalar.integer > 0);
    args[1] = result->value;
    api->release_result(result);
    CHECK(engine->tick(0.0) == ABI_OK);
    CHECK(remove_actor->invoke(remove_actor, 0, args, 2, &result) == ABI_OK);
    api->release_result(result);
    CHECK(destroy->invoke(destroy, 0, args, 1, &result) == ABI_OK);
    api->release_result(result);
    engine->request_exit();
    CHECK(engine->should_exit());
    CHECK(engine->shutdown() == ABI_OK);
    CHECK(create->invoke(create, 0, NULL, 0, &result) == ABI_NOT_FOUND);
    api->release_snapshot(view);
    CHECK(result && result->error);
    api->release_result(result);
    return 0;
}
