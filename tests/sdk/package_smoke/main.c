#include <CoronaEngineC.h>

#include <stdio.h>
#include <string.h>

static int check_ok(abi_status status, const char* what) {
    if (status == ABI_OK) return 1;
    fprintf(stderr, "%s failed: status=%u (%s)\n", what, status, engine_last_error());
    return 0;
}

int main(void) {
    engine_desc engine;
    memset(&engine, 0, sizeof engine);
    engine_desc_default(&engine, sizeof engine);
    engine.systems = SYSTEM_GEOMETRY | SYSTEM_MECHANICS;
    if (!check_ok(engine_initialize(&engine), "engine_initialize")) return 1;

    scene_desc test_scene_desc;
    memset(&test_scene_desc, 0, sizeof test_scene_desc);
    scene_desc_default(&test_scene_desc, sizeof test_scene_desc);
    test_scene_desc.name = "package-smoke";
    scene_handle scene = {0};
    if (!check_ok(scene_create(&test_scene_desc, &scene), "scene_create")) return 1;

    actor_desc test_actor_desc;
    memset(&test_actor_desc, 0, sizeof test_actor_desc);
    actor_desc_default(&test_actor_desc, sizeof test_actor_desc);
    test_actor_desc.name = "smoke-actor";
    test_actor_desc.guid = "smoke-actor";
    actor_handle actor = {0};
    if (!check_ok(actor_create(scene, &test_actor_desc, &actor), "actor_create")) return 1;

    if (!check_ok(engine_tick(0.0), "engine_tick")) return 1;
    if (!check_ok(actor_destroy(scene, actor), "actor_destroy")) return 1;
    if (!check_ok(scene_destroy(scene), "scene_destroy")) return 1;

    engine_request_exit();
    if (!check_ok(engine_shutdown(), "engine_shutdown")) return 1;
    puts("corona C ABI package smoke passed");
    return 0;
}
