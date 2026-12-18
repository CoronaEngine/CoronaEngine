#include <CoronaEngineC.h>

#include <stdio.h>
#include <string.h>

static int check_ok(ce_status status, const char* what) {
    if (status == CE_OK) return 1;
    fprintf(stderr, "%s failed: status=%u (%s)\n", what, status, ce_last_error());
    return 0;
}

int main(void) {
    ce_engine_desc engine;
    memset(&engine, 0, sizeof engine);
    ce_engine_desc_default(&engine, sizeof engine);
    engine.systems = CE_SYSTEM_GEOMETRY | CE_SYSTEM_MECHANICS;
    if (!check_ok(ce_initialize(&engine), "ce_initialize")) return 1;

    ce_scene_desc scene_desc;
    memset(&scene_desc, 0, sizeof scene_desc);
    ce_scene_desc_default(&scene_desc, sizeof scene_desc);
    scene_desc.name = "package-smoke";
    ce_scene scene = {0};
    if (!check_ok(ce_scene_create(&scene_desc, &scene), "ce_scene_create")) return 1;

    ce_actor_desc actor_desc;
    memset(&actor_desc, 0, sizeof actor_desc);
    ce_actor_desc_default(&actor_desc, sizeof actor_desc);
    actor_desc.name = "smoke-actor";
    actor_desc.guid = "smoke-actor";
    ce_actor actor = {0};
    if (!check_ok(ce_actor_create(scene, &actor_desc, &actor), "ce_actor_create")) return 1;

    if (!check_ok(ce_tick(0.0), "ce_tick")) return 1;
    if (!check_ok(ce_actor_destroy(scene, actor), "ce_actor_destroy")) return 1;
    if (!check_ok(ce_scene_destroy(scene), "ce_scene_destroy")) return 1;

    ce_request_exit();
    if (!check_ok(ce_shutdown(), "ce_shutdown")) return 1;
    puts("corona C ABI package smoke passed");
    return 0;
}
