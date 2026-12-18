#include <CoronaEngineC.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check(int condition, const char* expr, int line) {
    if (!condition) {
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++failures;
    }
}

#define CHECK(expr) check(!!(expr), #expr, __LINE__)

_Static_assert(sizeof(ce_header) == 8, "ce_header must be two uint32_t fields");
_Static_assert(sizeof(ce_scene) == 8, "ce_scene must be one uint64_t");
_Static_assert(sizeof(ce_actor) == 8, "ce_actor must be one uint64_t");
_Static_assert(sizeof(ce_camera) == 8, "ce_camera must be one uint64_t");
_Static_assert(sizeof(ce_model) == 8, "ce_model must be one uint64_t");

static void test_defaults(void) {
    ce_engine_desc engine;
    memset(&engine, 0xA5, sizeof engine);
    ce_engine_desc_default(&engine);
    CHECK(engine.header.size == sizeof engine);
    CHECK(engine.header.version == CE_STRUCT_VERSION);
    CHECK(engine.systems == CE_SYSTEMS_SCENE);
    CHECK(engine.tick_rate == 120);

    ce_scene_desc scene;
    memset(&scene, 0xA5, sizeof scene);
    ce_scene_desc_default(&scene);
    CHECK(scene.header.size == sizeof scene);
    CHECK(scene.name != NULL);
    CHECK(strcmp(scene.name, "") == 0);

    ce_geometry_desc geometry;
    memset(&geometry, 0xA5, sizeof geometry);
    ce_geometry_desc_default(&geometry);
    CHECK(geometry.header.size == sizeof geometry);
    CHECK(geometry.model != NULL);
    CHECK(strcmp(geometry.model, "") == 0);
    CHECK(geometry.model_id == 0);
    CHECK(geometry.import_flags == 0);
    CHECK(geometry.scale == 1.0f);

    ce_actor_desc actor;
    memset(&actor, 0xA5, sizeof actor);
    ce_actor_desc_default(&actor);
    CHECK(actor.header.size == sizeof actor);
    CHECK(actor.name != NULL && strcmp(actor.name, "") == 0);
    CHECK(actor.guid != NULL && strcmp(actor.guid, "") == 0);
    CHECK(actor.transform.position.x == 0.0f);
    CHECK(actor.transform.rotation.yaw == 0.0f);
    CHECK(actor.transform.scale.x == 1.0f);
    CHECK(actor.visible == 1);
    CHECK(actor.has_geometry == 0);
    CHECK(actor.geometry.header.size == sizeof actor.geometry);
    CHECK(actor.geometry.model != NULL && strcmp(actor.geometry.model, "") == 0);

    ce_camera_desc camera;
    memset(&camera, 0xA5, sizeof camera);
    ce_camera_desc_default(&camera);
    CHECK(camera.header.size == sizeof camera);
    CHECK(camera.pose.forward.z == 1.0f);
    CHECK(camera.pose.world_up.y == 1.0f);
    CHECK(camera.pose.fov == 45.0f);
    CHECK(camera.view.open == 0);
    CHECK(camera.view.width == 960);
    CHECK(camera.view.height == 540);
    CHECK(camera.projection.near_plane == 0.1f);
    CHECK(camera.projection.far_plane == 1000.0f);
    CHECK(camera.projection.mirrored == 0);
}

int main(void) {
    test_defaults();

    CHECK(ce_abi_version() == CE_ABI_VERSION);
    CHECK(strcmp(ce_status_string(CE_OK), "Ok") == 0);
    CHECK(strcmp(ce_status_string(CE_BUFFER_TOO_SMALL), "BufferTooSmall") == 0);
    CHECK(strcmp(ce_status_string(999u), "Unknown") == 0);
    CHECK(ce_last_error()[0] == '\0');

    CHECK(ce_initialized() == 0);
    CHECK(ce_should_exit() == 1);

    CHECK(ce_initialize(NULL) == CE_INVALID_ARGUMENT);
    CHECK(strlen(ce_last_error()) > 0);

    ce_engine_desc desc;
    ce_engine_desc_default(&desc);
    desc.tick_rate = 60;

    ce_engine_desc bad = desc;
    bad.header.version = CE_STRUCT_VERSION + 1;
    CHECK(ce_initialize(&bad) == CE_UNSUPPORTED);
    bad = desc;
    bad.header.size = 0;
    CHECK(ce_initialize(&bad) == CE_INVALID_ARGUMENT);
    bad = desc;
    bad.systems = CE_SYSTEM_OPTICS;
    CHECK(ce_initialize(&bad) == CE_INVALID_ARGUMENT);

    CHECK(ce_initialize(&desc) == CE_OK);
    CHECK(ce_last_error()[0] == '\0');
    CHECK(ce_initialized() == 1);
    CHECK(ce_should_exit() == 0);
    CHECK(ce_initialize(&desc) == CE_OK);
    CHECK(ce_tick(0.0) == CE_OK);
    CHECK(ce_flush() == CE_OK);

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd);
        sd.name = "main";
        ce_scene scene = {0};
        CHECK(ce_scene_create(NULL, &scene) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_create(&sd, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);
        CHECK(scene.bits != 0);

        size_t count = 0;
        CHECK(ce_engine_scene_count(&count) == CE_OK);
        CHECK(count == 1);
        ce_scene listed = {0};
        CHECK(ce_engine_scene_at(0, &listed) == CE_OK);
        CHECK(listed.bits == scene.bits);
        CHECK(ce_engine_scene_at(1, &listed) == CE_NOT_FOUND);

        char buffer[64];
        size_t size = 0;
        CHECK(ce_scene_name(scene, NULL, &size) == CE_BUFFER_TOO_SMALL);
        CHECK(size == 5); /* "main" + NUL */
        size = sizeof buffer;
        CHECK(ce_scene_name(scene, buffer, &size) == CE_OK);
        CHECK(strcmp(buffer, "main") == 0);
        CHECK(size == 5);
        size = 2;
        CHECK(ce_scene_name(scene, buffer, &size) == CE_BUFFER_TOO_SMALL);
        CHECK(size == 5);
        CHECK(ce_scene_name(scene, buffer, NULL) == CE_INVALID_ARGUMENT);

        uint64_t revision0 = 0;
        CHECK(ce_scene_revision(scene, &revision0) == CE_OK);
        CHECK(ce_scene_set_name(scene, "renamed") == CE_OK);
        size = sizeof buffer;
        CHECK(ce_scene_name(scene, buffer, &size) == CE_OK);
        CHECK(strcmp(buffer, "renamed") == 0);
        uint64_t revision1 = 0;
        CHECK(ce_scene_revision(scene, &revision1) == CE_OK);
        CHECK(revision1 > revision0);

        uint8_t flag = 0xFF;
        CHECK(ce_scene_enabled(scene, &flag) == CE_OK);
        CHECK(flag == 1);
        CHECK(ce_scene_set_enabled(scene, 0) == CE_OK);
        CHECK(ce_scene_enabled(scene, &flag) == CE_OK);
        CHECK(flag == 0);
        CHECK(ce_scene_simulation_enabled(scene, &flag) == CE_OK);
        CHECK(flag == 0);
        CHECK(ce_scene_set_simulation_enabled(scene, 1) == CE_OK);
        CHECK(ce_scene_simulation_enabled(scene, &flag) == CE_OK);
        CHECK(flag == 1);

        ce_aabb bounds;
        CHECK(ce_scene_bounds(scene, &bounds) == CE_OK);
        ce_asset_summary assets = {99, 99, 99};
        CHECK(ce_scene_assets(scene, &assets) == CE_OK);
        CHECK(assets.ready == 0 && assets.loading == 0 && assets.failed == 0);

        CHECK(ce_scene_destroy(scene) == CE_OK);
        CHECK(ce_engine_scene_count(&count) == CE_OK);
        CHECK(count == 0);
        size = sizeof buffer;
        CHECK(ce_scene_name(scene, buffer, &size) == CE_NOT_FOUND);
        CHECK(strlen(ce_last_error()) > 0);
        CHECK(ce_scene_destroy(scene) == CE_NOT_FOUND);
        CHECK(ce_engine_scene_count(&count) == CE_OK);
        CHECK(ce_last_error()[0] == '\0');
    }

    /* Task 3-4 add actor/model and camera checks here. */

    ce_request_exit();
    CHECK(ce_should_exit() == 1);
    CHECK(ce_shutdown() == CE_OK);
    CHECK(ce_initialized() == 0);
    CHECK(ce_should_exit() == 1);
    CHECK(ce_flush() == CE_SHUTTING_DOWN);
    CHECK(ce_initialize(&desc) == CE_UNSUPPORTED);

    if (failures != 0) {
        fprintf(stderr, "SdkCApiTests: %d failure(s)\n", failures);
        return 1;
    }
    printf("SdkCApiTests: all checks passed\n");
    return 0;
}
