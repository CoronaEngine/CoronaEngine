#include "scene_fixture/scene.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;
static const char* g_model_path = NULL;
static const char* g_self_path = NULL;

static void check(int condition, const char* expr, int line) {
    if (!condition) {
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++failures;
    }
}

#define CHECK(expr) check(!!(expr), #expr, __LINE__)

static int nearf(float a, float b) {
    return fabsf(a - b) < 1e-5f;
}

static int write_test_wav(const char* path) {
    static const unsigned char header[44] = {
        'R', 'I', 'F', 'F', 38, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
        0x40, 0x1F, 0, 0, 0x80, 0x3E, 0, 0, 2, 0, 16, 0,
        'd', 'a', 't', 'a', 2, 0, 0, 0,
    };
    static const unsigned char sample[2] = {0, 0};
    FILE* file = fopen(path, "wb");
    if (file == NULL) return 0;
    const int ok = fwrite(header, 1, sizeof header, file) == sizeof header &&
                   fwrite(sample, 1, sizeof sample, file) == sizeof sample;
    fclose(file);
    return ok;
}

_Static_assert(sizeof(struct_header) == 8, "struct_header must be two uint32_t fields");
_Static_assert(sizeof(scene_handle) == 8, "scene_handle must be one uint64_t");
_Static_assert(sizeof(actor_handle) == 8, "actor_handle must be one uint64_t");
_Static_assert(sizeof(camera_handle) == 8, "camera_handle must be one uint64_t");
_Static_assert(sizeof(model_handle) == 8, "model_handle must be one uint64_t");
_Static_assert(sizeof(sound_handle) == 8, "sound_handle must be one uint64_t");
_Static_assert(sizeof(screenshot_handle) == 8, "screenshot_handle must be one uint64_t");
_Static_assert(sizeof(trigger_handle) == 8, "trigger_handle must be one uint64_t");
_Static_assert(sizeof(trigger_events_handle) == 8, "trigger_events_handle must be one uint64_t");
_Static_assert(sizeof(engine_desc) == 16, "engine descriptor shape changed");
_Static_assert(sizeof(scene_desc) == 16, "scene descriptor shape changed");
_Static_assert(sizeof(geometry_desc) == 32, "geometry descriptor shape changed");
_Static_assert(offsetof(actor_desc, has_mechanics) == 96,
               "Phase 2A append offset changed");
_Static_assert(offsetof(actor_desc, materials) == 136,
               "Phase 2C append offset changed");
_Static_assert(offsetof(actor_desc, material_count) == 144,
               "material_count offset changed");
_Static_assert(offsetof(actor_desc, has_appearance) == 152,
               "has_appearance offset changed");
_Static_assert(offsetof(actor_desc, appearance) == 160,
               "appearance offset changed");
_Static_assert(sizeof(actor_desc) == 1128, "actor descriptor shape changed");
_Static_assert(offsetof(actor_desc, name) == 8, "actor name offset changed");
_Static_assert(offsetof(actor_desc, transform) == 24, "actor transform offset changed");
_Static_assert(offsetof(actor_desc, visible) == 60, "actor visibility offset changed");
_Static_assert(offsetof(actor_desc, geometry) == 64, "actor geometry offset changed");
_Static_assert(sizeof(mechanics_desc) == 32, "mechanics descriptor shape changed");
_Static_assert(sizeof(mechanics_state) == 24, "mechanics state shape changed");
_Static_assert(sizeof(move_input) == 24, "move input shape changed");
_Static_assert(sizeof(move_state) == 48, "move state shape changed");
_Static_assert(sizeof(environment_desc) == 52, "environment shape changed");
_Static_assert(sizeof(mat4) == 64, "matrix shape changed");
_Static_assert(sizeof(vision_settings) == 24, "vision settings shape changed");
_Static_assert(sizeof(material_texture) == 88, "material texture shape changed");
_Static_assert(sizeof(material_slot) == 120, "material slot shape changed");
_Static_assert(sizeof(principled_desc) == 968, "principled descriptor shape changed");
_Static_assert(sizeof(material_override) == 152, "material override shape changed");
_Static_assert(sizeof(material_state) == 84, "material state shape changed");
_Static_assert(offsetof(material_state, metallic) == 40, "material metallic offset changed");
_Static_assert(offsetof(material_state, double_sided) == 81,
               "material double_sided offset changed");
_Static_assert(offsetof(material_override, metallic) == 72,
               "material override metallic offset changed");
_Static_assert(sizeof(animation_state) == 40, "animation state shape changed");
_Static_assert(offsetof(animation_state, time_seconds) == 8,
               "animation time offset changed");
_Static_assert(offsetof(animation_state, paused) == 32,
               "animation paused offset changed");
_Static_assert(sizeof(animation_clip_info) == 8, "animation clip shape changed");
_Static_assert(sizeof(trigger_event) == 16, "trigger event shape changed");
_Static_assert(offsetof(trigger_event, entered) == 8, "trigger event entered offset changed");

static void test_defaults(void) {
    engine_desc engine;
    memset(&engine, 0xA5, sizeof engine);
    engine_desc_default(&engine, sizeof engine);
    CHECK(engine.header.size == sizeof engine);
    CHECK(engine.header.version == STRUCT_VERSION);
    CHECK(engine.systems == SYSTEMS_SCENE);
    CHECK(engine.tick_rate == 120);

    scene_desc scene;
    memset(&scene, 0xA5, sizeof scene);
    scene_desc_default(&scene, sizeof scene);
    CHECK(scene.header.size == sizeof scene);
    CHECK(scene.name != NULL);
    CHECK(strcmp(scene.name, "") == 0);

    geometry_desc geometry;
    memset(&geometry, 0xA5, sizeof geometry);
    geometry_desc_default(&geometry, sizeof geometry);
    CHECK(geometry.header.size == sizeof geometry);
    CHECK(geometry.model != NULL);
    CHECK(strcmp(geometry.model, "") == 0);
    CHECK(geometry.model_handle.bits == 0);
    CHECK(geometry.import_flags == 0);
    CHECK(geometry.scale == 1.0f);

    actor_desc actor;
    memset(&actor, 0xA5, sizeof actor);
    actor_desc_default(&actor, sizeof actor);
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
    CHECK(actor.has_mechanics == 0);
    CHECK(actor.mechanics.header.size == sizeof actor.mechanics);
    CHECK(actor.mechanics.body == BODY_DYNAMIC);
    CHECK(actor.materials == NULL);
    CHECK(actor.material_count == 0);
    CHECK(actor.has_appearance == 0);
    CHECK(actor.appearance.material != NULL &&
          strcmp(actor.appearance.material, "*") == 0);

    camera_desc camera;
    memset(&camera, 0xA5, sizeof camera);
    camera_desc_default(&camera, sizeof camera);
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

    mechanics_desc test_mechanics_desc;
    memset(&test_mechanics_desc, 0xA5, sizeof test_mechanics_desc);
    mechanics_desc_default(&test_mechanics_desc, sizeof test_mechanics_desc);
    CHECK(test_mechanics_desc.header.size == sizeof test_mechanics_desc);
    CHECK(test_mechanics_desc.header.version == STRUCT_VERSION);
    CHECK(test_mechanics_desc.body == BODY_DYNAMIC);
    CHECK(test_mechanics_desc.mass == 1.0f);
    CHECK(test_mechanics_desc.restitution == 0.8f);
    CHECK(test_mechanics_desc.damping == 0.99f);
    CHECK(test_mechanics_desc.lock_linear[0] == 0 && test_mechanics_desc.lock_linear[2] == 0);
    CHECK(test_mechanics_desc.lock_angular[0] == 0 && test_mechanics_desc.lock_angular[2] == 0);

    mechanics_state test_mechanics_state;
    memset(&test_mechanics_state, 0xA5, sizeof test_mechanics_state);
    mechanics_state_default(&test_mechanics_state);
    CHECK(test_mechanics_state.body == BODY_DYNAMIC);
    CHECK(test_mechanics_state.mass == 1.0f);
    CHECK(test_mechanics_state.restitution == 0.8f);
    CHECK(test_mechanics_state.damping == 0.99f);
    CHECK(test_mechanics_state.lock_linear[0] == 0 && test_mechanics_state.lock_angular[2] == 0);

    move_input test_move_input;
    memset(&test_move_input, 0xA5, sizeof test_move_input);
    move_input_default(&test_move_input);
    CHECK(test_move_input.dt == 1.0f / 60.0f);
    CHECK(test_move_input.jump == 0 && test_move_input.turn == 0);
    CHECK(test_move_input.facing == 0.0f);
    CHECK(test_move_input.velocity.x == 0.0f);

    environment_desc environment;
    memset(&environment, 0xA5, sizeof environment);
    environment_desc_default(&environment, sizeof environment);
    CHECK(environment.header.size == sizeof environment);
    CHECK(environment.header.version == STRUCT_VERSION);
    CHECK(environment.sun_direction.y == 1.0f);
    CHECK(environment.sun_intensity == 200.0f);
    CHECK(environment.sky_intensity == 300.0f);
    CHECK(environment.gravity.y == -9.8f);
    CHECK(environment.floor_y == 0.0f);
    CHECK(environment.floor_restitution == 0.6f);
    CHECK(environment.fixed_dt == 1.0f / 60.0f);

    mat4 identity;
    memset(&identity, 0xA5, sizeof identity);
    mat4_identity(&identity);
    CHECK(identity.m[0] == 1.0f && identity.m[5] == 1.0f && identity.m[10] == 1.0f &&
          identity.m[15] == 1.0f);
    CHECK(identity.m[1] == 0.0f && identity.m[12] == 0.0f);

    vision_settings vision_defaults;
    memset(&vision_defaults, 0xA5, sizeof vision_defaults);
    vision_settings_default(&vision_defaults);
    CHECK(vision_defaults.render_mode != NULL);
    CHECK(strcmp(vision_defaults.render_mode, "restir") == 0);
    CHECK(vision_defaults.denoiser != NULL);
    CHECK(strcmp(vision_defaults.denoiser, "relax") == 0);
    CHECK(vision_defaults.denoise == 1);

    sound_desc sound_defaults;
    memset(&sound_defaults, 0xA5, sizeof sound_defaults);
    sound_desc_default(&sound_defaults, sizeof sound_defaults);
    CHECK(sound_defaults.header.size == sizeof sound_defaults);
    CHECK(sound_defaults.header.version == STRUCT_VERSION);
    CHECK(sound_defaults.path != NULL && strcmp(sound_defaults.path, "") == 0);
    CHECK(sound_defaults.volume == 1.0f);
    CHECK(sound_defaults.loop == 0);
    CHECK(sound_defaults.source.bits == 0);

    screenshot_desc screenshot_defaults;
    memset(&screenshot_defaults, 0xA5, sizeof screenshot_defaults);
    screenshot_desc_default(&screenshot_defaults, sizeof screenshot_defaults);
    CHECK(screenshot_defaults.header.size == sizeof screenshot_defaults);
    CHECK(screenshot_defaults.header.version == STRUCT_VERSION);
    CHECK(screenshot_defaults.path != NULL &&
          strcmp(screenshot_defaults.path, "") == 0);
    CHECK(screenshot_defaults.camera.bits == 0);
    CHECK(screenshot_defaults.render_frames == 0);
    CHECK(screenshot_defaults.warmup_frames == 0);
    CHECK(screenshot_defaults.timings_path != NULL &&
          strcmp(screenshot_defaults.timings_path, "") == 0);

    material_texture texture_defaults;
    memset(&texture_defaults, 0xA5, sizeof texture_defaults);
    material_texture_default(&texture_defaults);
    CHECK(texture_defaults.path != NULL && strcmp(texture_defaults.path, "") == 0);
    CHECK(texture_defaults.encoding != NULL &&
          strcmp(texture_defaults.encoding, "srgb") == 0);
    CHECK(texture_defaults.has_resource_id == 0);
    CHECK(texture_defaults.uv[0] == 1.0f && texture_defaults.uv[4] == 1.0f &&
          texture_defaults.uv[8] == 1.0f);
    CHECK(texture_defaults.wrap != NULL && strcmp(texture_defaults.wrap, "repeat") == 0);
    CHECK(texture_defaults.filter != NULL &&
          strcmp(texture_defaults.filter, "bilinear") == 0);

    material_slot slot_defaults;
    memset(&slot_defaults, 0xA5, sizeof slot_defaults);
    material_slot_default(&slot_defaults);
    CHECK(slot_defaults.has_constant == 0);
    CHECK(slot_defaults.has_texture == 0);
    CHECK(slot_defaults.texture_sqrt == 0);

    principled_desc appearance_defaults;
    memset(&appearance_defaults, 0xA5, sizeof appearance_defaults);
    principled_desc_default(&appearance_defaults);
    CHECK(appearance_defaults.material != NULL &&
          strcmp(appearance_defaults.material, "*") == 0);
    CHECK(appearance_defaults.has_index == 0);
    CHECK(appearance_defaults.base_color.has_constant == 0);
    CHECK(appearance_defaults.base_color.has_texture == 0);
    CHECK(appearance_defaults.has_normal == 0);
    CHECK(appearance_defaults.has_emission == 0);
    CHECK(appearance_defaults.two_sided == 0);

    material_override override_defaults;
    memset(&override_defaults, 0xA5, sizeof override_defaults);
    material_override_default(&override_defaults);
    CHECK(override_defaults.name != NULL &&
          strcmp(override_defaults.name, "*") == 0);
    CHECK(override_defaults.has_metallic == 0);
    CHECK(override_defaults.has_roughness == 0);
    CHECK(override_defaults.has_unlit == 0);
    CHECK(override_defaults.has_double_sided == 0);

    /* A caller built against an older, smaller descriptor must not be
       overwritten past the size it passed. */
    actor_desc partial;
    memset(&partial, 0xA5, sizeof partial);
    const size_t partial_size = offsetof(actor_desc, geometry);
    actor_desc_default(&partial, partial_size);
    CHECK(partial.header.size == partial_size);
    CHECK(partial.header.version == STRUCT_VERSION);
    CHECK(partial.name != NULL && strcmp(partial.name, "") == 0);
    CHECK(partial.transform.scale.x == 1.0f);
    CHECK(partial.visible == 1);
    CHECK(partial.has_geometry == 0);
    {
        const unsigned char* bytes = (const unsigned char*)&partial;
        int untouched = 1;
        for (size_t i = partial_size; i < sizeof partial; ++i) {
            if (bytes[i] != 0xA5) untouched = 0;
        }
        CHECK(untouched);
    }
}

static const reflection_function* find_function(const reflection_snapshot* snapshot, const char* name) {
    for (size_t i = 0; i < snapshot->function_count; ++i)
        if (!strcmp(snapshot->functions[i].name, name)) return &snapshot->functions[i];
    return NULL;
}

static void test_scene_reflection(const reflection_api* api) {
    const reflection_snapshot* view = NULL;
    CHECK(api->acquire_snapshot(&view) == ABI_OK);
    const reflection_function* create = find_function(view, "engine.create_scene");
    const reflection_function* list = find_function(view, "engine.scenes");
    const reflection_function* destroy = NULL;
    const reflection_member* property = NULL;
    for (size_t i = 0; i < view->type_count; ++i) {
        const reflection_type* type = &view->types[i];
        if (strcmp(type->name, "Scene")) continue;
        for (size_t j = 0; j < type->method_count; ++j)
            if (!strcmp(type->methods[j].name, "Scene.destroy")) destroy = &type->methods[j];
        for (size_t j = 0; j < type->property_count; ++j)
            if (!strcmp(type->properties[j].name, "name")) property = &type->properties[j];
    }
    CHECK(create && list && destroy && property);
    const reflection_result* result = NULL;
    size_t count = 0;
    reflection_value name = {0};
    name.type = VALUE_STRING;
    name.text = "a\0b";
    name.text_size = 3;
    CHECK(create->invoke(create, 0, &name, 1, &result) == ABI_OK);
    uint64_t scene = 0;
    CHECK(result->value.type == VALUE_OBJECT && api->retain(result->value.handle, &scene) == ABI_OK);
    api->release_result(result);
    CHECK(list->invoke(list, 0, NULL, 0, &result) == ABI_OK);
    CHECK(result->value.type == VALUE_LIST && result->value.count == 1);
    const reflection_result* field = NULL;
    CHECK(property->get(property, result->value.items[0].handle, &field) == ABI_OK);
    CHECK(field->value.type == VALUE_STRING && field->value.text_size == 3 &&
          memcmp(field->value.text, "a\0b", 3) == 0);
    api->release_result(field);
    api->release_result(result);
    CHECK(engine_scene_count(&count) == ABI_OK && count == 1);
    CHECK(destroy->invoke(destroy, scene, NULL, 0, &result) == ABI_OK);
    CHECK(api->release(scene) == ABI_OK);
    api->release_result(result);
    api->release_snapshot(view);
    CHECK(engine_scene_count(&count) == ABI_OK && count == 0);
}

int main(int argc, char** argv) {
    if (argc > 1) g_model_path = argv[1];
    g_self_path = argv[0];
    test_defaults();

    CHECK(ABI_VERSION == 6u && !get_engine_api(5u) && !get_engine_api(ABI_VERSION + 1));
    const engine_api* engine_table = get_engine_api(ABI_VERSION);
    CHECK(engine_table && engine_table->header.size == sizeof(engine_api));
    const reflection_api* api = engine_table->reflection;
    CHECK(api != NULL);
    if (api == NULL) return 1;
    CHECK(api->header.version == ABI_VERSION);
    CHECK(api->header.size >= sizeof *api);
    CHECK(strcmp(status_string(ABI_OK), "Ok") == 0);
    CHECK(strcmp(status_string(ABI_BUFFER_TOO_SMALL), "BufferTooSmall") == 0);
    CHECK(strcmp(status_string(999u), "Unknown") == 0);
    CHECK(engine_last_error()[0] == '\0');

    CHECK(engine_initialized() == 0);
    CHECK(engine_should_exit() == 1);

    CHECK(engine_initialize(NULL) == ABI_INVALID_ARGUMENT);
    CHECK(strlen(engine_last_error()) > 0);

    engine_desc desc;
    engine_desc_default(&desc, sizeof desc);
    desc.tick_rate = 60;

    engine_desc bad = desc;
    bad.header.version = STRUCT_VERSION + 1;
    CHECK(engine_initialize(&bad) == ABI_UNSUPPORTED);
    bad = desc;
    bad.header.size = 0;
    CHECK(engine_initialize(&bad) == ABI_INVALID_ARGUMENT);
    bad = desc;
    bad.systems = SYSTEM_OPTICS;
    CHECK(engine_initialize(&bad) == ABI_INVALID_ARGUMENT);
    bad = desc;
    bad.systems = SYSTEM_UI; /* the C ABI exposes the scene SDK only */
    CHECK(engine_initialize(&bad) == ABI_INVALID_ARGUMENT);

    CHECK(engine_initialize(&desc) == ABI_OK);
    CHECK(engine_last_error()[0] == '\0');
    CHECK(engine_initialized() == 1);
    CHECK(engine_should_exit() == 0);
    CHECK(engine_initialize(&desc) == ABI_OK);
    test_scene_reflection(api);
    CHECK(engine_tick(0.0) == ABI_OK);
    CHECK(engine_flush() == ABI_OK);

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "main";
        {
            scene_desc bad_desc;
            scene_desc_default(&bad_desc, sizeof bad_desc);
            bad_desc.name = "bad";
            bad_desc.header.version = STRUCT_VERSION + 1;
            scene_handle bad_scene = {0};
            CHECK(scene_create(&bad_desc, &bad_scene) == ABI_UNSUPPORTED);
            CHECK(bad_scene.bits == 0);

            scene_desc_default(&bad_desc, sizeof bad_desc);
            bad_desc.name = "bad";
            bad_desc.header.version = 0;
            CHECK(scene_create(&bad_desc, &bad_scene) == ABI_INVALID_ARGUMENT);

            scene_desc_default(&bad_desc, sizeof bad_desc);
            bad_desc.name = "bad";
            bad_desc.header.size = sizeof(struct_header);
            CHECK(scene_create(&bad_desc, &bad_scene) == ABI_INVALID_ARGUMENT);

            struct {
                scene_desc desc;
                unsigned char extra[16];
            } large;
            memset(&large, 0xA5, sizeof large);
            scene_desc_default(&large.desc, sizeof large.desc);
            large.desc.name = "large";
            large.desc.header.size = sizeof large;
            scene_handle large_scene = {0};
            CHECK(scene_create(&large.desc, &large_scene) == ABI_OK);
            CHECK(scene_destroy(large_scene) == ABI_OK);
        }
        scene_handle scene = {0};
        CHECK(scene_create(NULL, &scene) == ABI_INVALID_ARGUMENT);
        CHECK(scene_create(&sd, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(scene_create(&sd, &scene) == ABI_OK);
        CHECK(scene.bits != 0);

        size_t count = 0;
        CHECK(engine_scene_count(&count) == ABI_OK);
        CHECK(count == 1);
        scene_handle listed = {0};
        CHECK(engine_scene_at(0, &listed) == ABI_OK);
        CHECK(listed.bits == scene.bits);
        CHECK(engine_scene_at(1, &listed) == ABI_NOT_FOUND);

        char buffer[64];
        size_t size = 0;
        CHECK(scene_name(scene, NULL, &size) == ABI_BUFFER_TOO_SMALL);
        CHECK(size == 5); /* "main" + NUL */
        size = sizeof buffer;
        CHECK(scene_name(scene, buffer, &size) == ABI_OK);
        CHECK(strcmp(buffer, "main") == 0);
        CHECK(size == 5);
        size = 2;
        CHECK(scene_name(scene, buffer, &size) == ABI_BUFFER_TOO_SMALL);
        CHECK(size == 5);
        char exact[6];
        memset(exact, 0x7F, sizeof exact);
        size_t exact_size = 5;
        CHECK(scene_name(scene, exact, &exact_size) == ABI_OK);
        CHECK(exact_size == 5);
        CHECK(memcmp(exact, "main", 5) == 0);
        CHECK(exact[5] == 0x7F);
        CHECK(scene_name(scene, buffer, NULL) == ABI_INVALID_ARGUMENT);

        uint64_t revision0 = 0;
        CHECK(scene_revision(scene, &revision0) == ABI_OK);
        CHECK(scene_set_name(scene, "renamed") == ABI_OK);
        size = sizeof buffer;
        CHECK(scene_name(scene, buffer, &size) == ABI_OK);
        CHECK(strcmp(buffer, "renamed") == 0);
        uint64_t revision1 = 0;
        CHECK(scene_revision(scene, &revision1) == ABI_OK);
        CHECK(revision1 > revision0);

        uint8_t flag = 0xFF;
        CHECK(scene_enabled(scene, &flag) == ABI_OK);
        CHECK(flag == 1);
        CHECK(scene_set_enabled(scene, 0) == ABI_OK);
        CHECK(scene_enabled(scene, &flag) == ABI_OK);
        CHECK(flag == 0);
        CHECK(scene_simulation_enabled(scene, &flag) == ABI_OK);
        CHECK(flag == 0);
        CHECK(scene_set_simulation_enabled(scene, 1) == ABI_OK);
        CHECK(scene_simulation_enabled(scene, &flag) == ABI_OK);
        CHECK(flag == 1);

        aabb bounds;
        CHECK(scene_bounds(scene, &bounds) == ABI_OK);
        asset_summary assets = {99, 99, 99};
        CHECK(scene_assets(scene, &assets) == ABI_OK);
        CHECK(assets.ready == 0 && assets.loading == 0 && assets.failed == 0);

        CHECK(scene_destroy(scene) == ABI_OK);
        CHECK(engine_scene_count(&count) == ABI_OK);
        CHECK(count == 0);
        size = sizeof buffer;
        CHECK(scene_name(scene, buffer, &size) == ABI_NOT_FOUND);
        CHECK(strlen(engine_last_error()) > 0);
        CHECK(scene_destroy(scene) == ABI_NOT_FOUND);
        CHECK(engine_scene_count(&count) == ABI_OK);
        CHECK(engine_last_error()[0] == '\0');
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "actors";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        {
            actor_desc bad_actor_desc;
            actor_desc_default(&bad_actor_desc, sizeof bad_actor_desc);
            bad_actor_desc.name = "bad";
            bad_actor_desc.header.version = STRUCT_VERSION + 1;
            actor_handle bad_actor = {0};
            CHECK(actor_create(scene, &bad_actor_desc, &bad_actor) == ABI_UNSUPPORTED);

            actor_desc_default(&bad_actor_desc, sizeof bad_actor_desc);
            bad_actor_desc.name = "bad";
            bad_actor_desc.has_geometry = 1;
            bad_actor_desc.geometry.header.version = STRUCT_VERSION + 1;
            CHECK(actor_create(scene, &bad_actor_desc, &bad_actor) == ABI_UNSUPPORTED);
        }

        actor_desc ad;
        actor_desc_default(&ad, sizeof ad);
        ad.name = "cube";
        ad.guid = "guid-cube";
        ad.transform.position.x = 1.0f;
        ad.transform.position.y = 2.0f;
        ad.transform.position.z = 3.0f;
        ad.transform.rotation.yaw = 0.5f;
        ad.transform.scale.x = 2.0f;
        ad.transform.scale.y = 2.0f;
        ad.transform.scale.z = 2.0f;
        ad.visible = 1;

        actor_handle actor = {0};
        scene_handle no_scene = {0};
        CHECK(actor_create(no_scene, &ad, &actor) == ABI_INVALID_ARGUMENT);
        CHECK(actor_create(scene, NULL, &actor) == ABI_INVALID_ARGUMENT);
        CHECK(actor_create(scene, &ad, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(actor_create(scene, &ad, &actor) == ABI_OK);
        CHECK(actor.bits != 0);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);

        size_t count = 0;
        CHECK(scene_actor_count(scene, &count) == ABI_OK);
        CHECK(count == 1);
        actor_handle listed = {0};
        CHECK(scene_actor_at(scene, 0, &listed) == ABI_OK);
        CHECK(listed.bits == actor.bits);
        CHECK(scene_actor_at(scene, 1, &listed) == ABI_NOT_FOUND);

        transform_data transform;
        CHECK(actor_get_transform(scene, actor, &transform) == ABI_OK);
        CHECK(transform.position.x == 1.0f && transform.position.y == 2.0f &&
              transform.position.z == 3.0f);
        CHECK(transform.rotation.yaw == 0.5f);
        CHECK(transform.scale.x == 2.0f);
        transform.position.x = 4.0f;
        transform.position.y = 5.0f;
        transform.position.z = 6.0f;
        CHECK(actor_set_transform(scene, actor, &transform) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(actor_get_transform(scene, actor, &transform) == ABI_OK);
        CHECK(transform.position.x == 4.0f && transform.position.y == 5.0f &&
              transform.position.z == 6.0f);

        char buffer[64];
        size_t size = 0;
        CHECK(actor_name(scene, actor, NULL, &size) == ABI_BUFFER_TOO_SMALL);
        CHECK(size == 5); /* "cube" + NUL */
        size = sizeof buffer;
        CHECK(actor_name(scene, actor, buffer, &size) == ABI_OK);
        CHECK(strcmp(buffer, "cube") == 0);
        char actor_exact[6];
        memset(actor_exact, 0x7F, sizeof actor_exact);
        size_t actor_exact_size = 5;
        CHECK(actor_name(scene, actor, actor_exact, &actor_exact_size) == ABI_OK);
        CHECK(actor_exact_size == 5);
        CHECK(memcmp(actor_exact, "cube", 5) == 0);
        CHECK(actor_exact[5] == 0x7F);
        CHECK(actor_set_name(scene, actor, "crate") == ABI_OK);
        size = sizeof buffer;
        CHECK(actor_name(scene, actor, buffer, &size) == ABI_OK);
        CHECK(strcmp(buffer, "crate") == 0);
        size = sizeof buffer;
        CHECK(actor_guid(scene, actor, buffer, &size) == ABI_OK);
        CHECK(strcmp(buffer, "guid-cube") == 0);
        size = sizeof buffer;
        CHECK(actor_model_path(scene, actor, buffer, &size) == ABI_OK);
        CHECK(strcmp(buffer, "") == 0);

        uint8_t visible = 0;
        CHECK(actor_visible(scene, actor, &visible) == ABI_OK);
        CHECK(visible == 1);
        CHECK(actor_set_visible(scene, actor, 0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(actor_visible(scene, actor, &visible) == ABI_OK);
        CHECK(visible == 0);

        asset_state state = 0xFFFFFFFFu;
        CHECK(actor_asset_state(scene, actor, &state) == ABI_OK);
        CHECK(state == ASSET_READY);

        CHECK(actor_destroy(scene, actor) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(scene_actor_count(scene, &count) == ABI_OK);
        CHECK(count == 0);
        CHECK(actor_get_transform(scene, actor, &transform) == ABI_NOT_FOUND);
        CHECK(actor_destroy(scene, actor) == ABI_NOT_FOUND);

        geometry_desc geometry;
        geometry_desc_default(&geometry, sizeof geometry);
        model_handle model = {0};
        {
            geometry_desc bad_geometry;
            geometry_desc_default(&bad_geometry, sizeof bad_geometry);
            bad_geometry.header.version = STRUCT_VERSION + 1;
            CHECK(model_import(scene, g_self_path, &bad_geometry, &model) ==
                  ABI_UNSUPPORTED);
        }
        CHECK(model_import(scene, NULL, &geometry, &model) == ABI_INVALID_ARGUMENT);
        CHECK(model_import(scene, "", &geometry, &model) == ABI_INVALID_ARGUMENT);
        CHECK(model_import(scene, "x.fbx", NULL, &model) == ABI_INVALID_ARGUMENT);
        CHECK(model_import(scene, "x.fbx", &geometry, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(model_state(scene, (model_handle){0}, &state) == ABI_INVALID_ARGUMENT);
        CHECK(model_release(scene, (model_handle){0}) == ABI_INVALID_ARGUMENT);

        if (g_model_path != NULL) {
            geometry.model = g_model_path;
            CHECK(model_import(scene, g_model_path, &geometry, &model) == ABI_OK);
            CHECK(model.bits != 0);
            CHECK(model_state(scene, model, &state) == ABI_OK);
            CHECK(state <= ASSET_FAILED);
            CHECK(model_release(scene, model) == ABI_OK);

            actor_desc model_actor;
            actor_desc_default(&model_actor, sizeof model_actor);
            model_actor.name = "modeled";
            model_actor.has_geometry = 1;
            model_actor.geometry = geometry;
            actor_handle model_handle = {0};
            CHECK(actor_create(scene, &model_actor, &model_handle) == ABI_OK);
            size = sizeof buffer;
            CHECK(actor_model_path(scene, model_handle, buffer, &size) == ABI_OK);
            CHECK(strcmp(buffer, g_model_path) == 0);
            CHECK(actor_destroy(scene, model_handle) == ABI_OK);
        }

        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "mechanics";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        actor_desc mech_desc;
        actor_desc_default(&mech_desc, sizeof mech_desc);
        mech_desc.name = "mechanical";
        mech_desc.has_mechanics = 1;
        actor_handle mechanical = {0};
        CHECK(actor_create(scene, &mech_desc, &mechanical) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        uint8_t has_body = 0;
        CHECK(actor_has_body(scene, mechanical, &has_body) == ABI_OK);
        CHECK(has_body == 1);

        mechanics_state state;
        memset(&state, 0xA5, sizeof state);
        CHECK(actor_get_mechanics(scene, mechanical, &state) == ABI_OK);
        CHECK(state.body == BODY_DYNAMIC);
        CHECK(state.mass == 1.0f);
        CHECK(state.restitution == 0.8f);
        CHECK(state.damping == 0.99f);

        mechanics_state changed;
        mechanics_state_default(&changed);
        changed.body = BODY_STATIC;
        changed.mass = 5.0f;
        changed.restitution = 0.5f;
        CHECK(actor_set_mechanics(scene, mechanical, &changed) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(actor_get_mechanics(scene, mechanical, &state) == ABI_OK);
        CHECK(state.body == BODY_STATIC);
        CHECK(state.mass == 5.0f);
        CHECK(state.restitution == 0.5f);
        changed.mass = 0.0f;
        CHECK(actor_set_mechanics(scene, mechanical, &changed) == ABI_INVALID_ARGUMENT);

        mat4 matrix;
        CHECK(actor_get_matrix(scene, mechanical, &matrix) == ABI_OK);
        CHECK(nearf(matrix.m[0], 1.0f) && nearf(matrix.m[5], 1.0f));
        CHECK(nearf(matrix.m[10], 1.0f) && nearf(matrix.m[15], 1.0f));
        mat4_identity(&matrix);
        matrix.m[12] = 4.0f;
        matrix.m[13] = 5.0f;
        matrix.m[14] = 6.0f;
        CHECK(actor_set_matrix(scene, mechanical, &matrix) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(actor_get_matrix(scene, mechanical, &matrix) == ABI_OK);
        CHECK(nearf(matrix.m[12], 4.0f) && nearf(matrix.m[13], 5.0f) &&
              nearf(matrix.m[14], 6.0f));
        CHECK(actor_get_matrix(scene, mechanical, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(actor_set_matrix(scene, mechanical, NULL) == ABI_INVALID_ARGUMENT);

        aabb bounds;
        CHECK(actor_get_bounds(scene, mechanical, &bounds) == ABI_OK);
        move_state test_move_state;
        memset(&test_move_state, 0xA5, sizeof test_move_state);
        CHECK(actor_get_move_state(scene, mechanical, &test_move_state) == ABI_OK);
        CHECK(test_move_state.valid == 0);
        CHECK(test_move_state.status == ABI_NOT_READY);
        move_input test_move_input;
        move_input_default(&test_move_input);
        test_move_input.dt = 0.0f;
        CHECK(actor_move(scene, mechanical, &test_move_input) == ABI_INVALID_ARGUMENT);
        CHECK(actor_move(scene, mechanical, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(actor_set_foot_plant(scene, mechanical, NULL, 3, 0.88f, 0.8f) ==
              ABI_INVALID_ARGUMENT);
        CHECK(actor_clear_foot_plant(scene, mechanical, NULL) == ABI_INVALID_ARGUMENT);

        actor_desc plain_desc;
        actor_desc_default(&plain_desc, sizeof plain_desc);
        plain_desc.name = "plain";
        actor_handle plain = {0};
        CHECK(actor_create(scene, &plain_desc, &plain) == ABI_OK);
        CHECK(actor_has_body(scene, plain, &has_body) == ABI_OK);
        CHECK(has_body == 0);
        CHECK(actor_set_mechanics(scene, plain, &changed) == ABI_NOT_FOUND);

        actor_desc old_desc;
        memset(&old_desc, 0xA5, sizeof old_desc);
        const size_t old_size = offsetof(actor_desc, has_mechanics);
        actor_desc_default(&old_desc, old_size);
        old_desc.name = "old-actor";
        old_desc.has_mechanics = 1; /* outside the declared old size: must be ignored */
        CHECK(old_desc.header.size == old_size);
        actor_handle old_actor = {0};
        CHECK(actor_create(scene, &old_desc, &old_actor) == ABI_OK);
        CHECK(actor_has_body(scene, old_actor, &has_body) == ABI_OK);
        CHECK(has_body == 0);

        CHECK(actor_destroy(scene, mechanical) == ABI_OK);
        CHECK(actor_destroy(scene, plain) == ABI_OK);
        CHECK(actor_destroy(scene, old_actor) == ABI_OK);
        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "environment";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);

        environment_desc read_environment;
        environment_desc_default(&read_environment, sizeof read_environment);
        CHECK(scene_get_environment(scene, &read_environment) == ABI_OK);
        CHECK(read_environment.sun_direction.y == 1.0f);
        CHECK(read_environment.sun_intensity == 200.0f);
        CHECK(read_environment.sky_intensity == 300.0f);
        CHECK(read_environment.gravity.y == -9.8f);
        CHECK(read_environment.floor_restitution == 0.6f);

        environment_desc environment;
        environment_desc_default(&environment, sizeof environment);
        environment.sun_direction.x = 0.5f;
        environment.sun_intensity = 12.5f;
        environment.sky_intensity = 34.5f;
        environment.gravity.y = -3.25f;
        environment.floor_y = 1.5f;
        environment.floor_restitution = 0.25f;
        environment.fixed_dt = 1.0f / 30.0f;
        CHECK(scene_set_environment(scene, &environment) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        environment_desc read_back;
        environment_desc_default(&read_back, sizeof read_back);
        CHECK(scene_get_environment(scene, &read_back) == ABI_OK);
        CHECK(read_back.sun_direction.x == 0.5f);
        CHECK(read_back.sun_intensity == 12.5f);
        CHECK(read_back.sky_intensity == 34.5f);
        CHECK(read_back.gravity.y == -3.25f);
        CHECK(read_back.floor_y == 1.5f);
        CHECK(read_back.floor_restitution == 0.25f);
        CHECK(read_back.fixed_dt == 1.0f / 30.0f);

        reflection_value preserve = {0};
        CHECK(scene_set_environment_with_lighting(scene, &environment, &preserve) == ABI_OK);
        CHECK(scene_set_environment_with_lighting(scene, &environment, NULL) ==
              ABI_INVALID_ARGUMENT);
        environment.header.version = STRUCT_VERSION + 1;
        CHECK(scene_set_environment(scene, &environment) == ABI_UNSUPPORTED);
        CHECK(scene_set_environment(scene, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(scene_get_environment(scene, NULL) == ABI_INVALID_ARGUMENT);

        actor_desc test_actor_desc;
        actor_desc_default(&test_actor_desc, sizeof test_actor_desc);
        test_actor_desc.name = "guid-actor";
        test_actor_desc.guid = "lookup-guid";
        actor_handle actor = {0};
        CHECK(actor_create(scene, &test_actor_desc, &actor) == ABI_OK);
        actor_handle found = {0};
        CHECK(scene_actor_by_guid(scene, "lookup-guid", &found) == ABI_OK);
        CHECK(found.bits == actor.bits);
        CHECK(scene_actor_by_guid(scene, "missing-guid", &found) == ABI_NOT_FOUND);
        CHECK(scene_actor_by_guid(scene, NULL, &found) == ABI_INVALID_ARGUMENT);
        CHECK(scene_actor_by_guid(scene, "lookup-guid", NULL) == ABI_INVALID_ARGUMENT);

        camera_desc test_camera_desc;
        camera_desc_default(&test_camera_desc, sizeof test_camera_desc);
        camera_handle camera1 = {0};
        camera_handle camera2 = {0};
        CHECK(camera_create(scene, &test_camera_desc, &camera1) == ABI_OK);
        CHECK(camera_create(scene, &test_camera_desc, &camera2) == ABI_OK);
        size_t camera_count = 0;
        CHECK(scene_camera_count(scene, &camera_count) == ABI_OK);
        CHECK(camera_count == 2);
        camera_handle listed = {0};
        CHECK(scene_camera_at(scene, 0, &listed) == ABI_OK);
        CHECK(listed.bits == camera1.bits);
        CHECK(scene_camera_at(scene, 1, &listed) == ABI_OK);
        CHECK(listed.bits == camera2.bits);
        CHECK(scene_camera_at(scene, 2, &listed) == ABI_NOT_FOUND);
        camera_handle active = {0};
        CHECK(scene_active_camera(scene, &active) == ABI_OK);
        CHECK(active.bits == camera1.bits);
        CHECK(scene_set_active_camera(scene, camera2) == ABI_OK);
        CHECK(scene_active_camera(scene, &active) == ABI_OK);
        CHECK(active.bits == camera2.bits);
        CHECK(scene_active_camera(scene, NULL) == ABI_INVALID_ARGUMENT);

        CHECK(camera_destroy(scene, camera1) == ABI_OK);
        CHECK(camera_destroy(scene, camera2) == ABI_OK);
        CHECK(actor_destroy(scene, actor) == ABI_OK);
        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "audio";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        sound_desc desc;
        sound_desc_default(&desc, sizeof desc);
        sound_handle sound = {0};
        CHECK(scene_play_sound(scene, NULL, &sound) == ABI_INVALID_ARGUMENT);
        CHECK(scene_play_sound(scene, &desc, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(scene_play_sound(scene, &desc, &sound) == ABI_INVALID_ARGUMENT);
        desc.header.version = STRUCT_VERSION + 1;
        CHECK(scene_play_sound(scene, &desc, &sound) == ABI_UNSUPPORTED);
        desc.header.version = STRUCT_VERSION;
        desc.path = "ghost.ogg";
        desc.source = (actor_handle){0xDEADBEEF12345678ull};
        CHECK(scene_play_sound(scene, &desc, &sound) == ABI_NOT_FOUND);
        uint32_t count = 99;
        CHECK(scene_sound_count(scene, &count) == ABI_OK);
        CHECK(count == 0);
        CHECK(scene_stop_sound(scene, (sound_handle){0}) == ABI_INVALID_ARGUMENT);
        CHECK(scene_stop_sound(scene, (sound_handle){0xDEADBEEF12345678ull}) == ABI_NOT_FOUND);
        CHECK(scene_sound_count(scene, NULL) == ABI_INVALID_ARGUMENT);

        const char* wav_path = "c_api_audio_smoke.wav";
        CHECK(write_test_wav(wav_path));
        scene_desc other_desc;
        scene_desc_default(&other_desc, sizeof other_desc);
        other_desc.name = "audio-other";
        scene_handle other_scene = {0};
        CHECK(scene_create(&other_desc, &other_scene) == ABI_OK);
        desc.path = wav_path;
        desc.source = (actor_handle){0};
        desc.loop = 0;
        desc.volume = 0.5f;
        CHECK(scene_play_sound(scene, &desc, &sound) == ABI_OK);
        CHECK(sound.bits != 0);
        count = 0;
        CHECK(scene_sound_count(scene, &count) == ABI_OK);
        CHECK(count == 1);
        CHECK(scene_stop_sound(other_scene, sound) == ABI_NOT_FOUND);
        CHECK(scene_stop_sound(scene, sound) == ABI_OK);
        CHECK(scene_sound_count(scene, &count) == ABI_OK);
        CHECK(count == 0);
        CHECK(scene_stop_sound(scene, sound) == ABI_NOT_FOUND);
        CHECK(scene_destroy(other_scene) == ABI_OK);
        remove(wav_path);
        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "screenshots";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        screenshot_desc desc;
        screenshot_desc_default(&desc, sizeof desc);
        screenshot_handle shot = {0};
        CHECK(scene_request_screenshot(scene, NULL, &shot) == ABI_INVALID_ARGUMENT);
        CHECK(scene_request_screenshot(scene, &desc, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(scene_request_screenshot(scene, &desc, &shot) == ABI_INVALID_ARGUMENT);
        desc.header.version = STRUCT_VERSION + 1;
        CHECK(scene_request_screenshot(scene, &desc, &shot) == ABI_UNSUPPORTED);
        desc.header.version = STRUCT_VERSION;
        desc.path = "ghost.png";
        desc.camera = (camera_handle){0xDEADBEEF12345678ull};
        CHECK(scene_request_screenshot(scene, &desc, &shot) == ABI_NOT_FOUND);

        screenshot_state state;
        CHECK(scene_screenshot_state(scene, (screenshot_handle){0}, &state) ==
              ABI_INVALID_ARGUMENT);
        CHECK(scene_screenshot_state(scene, (screenshot_handle){0xDEADBEEF12345678ull},
                                        &state) == ABI_NOT_FOUND);
        CHECK(scene_screenshot_state(scene, (screenshot_handle){0}, NULL) ==
              ABI_INVALID_ARGUMENT);
        char path[64];
        size_t path_size = sizeof path;
        CHECK(scene_screenshot_path(scene, (screenshot_handle){0}, path, &path_size) ==
              ABI_INVALID_ARGUMENT);
        CHECK(scene_screenshot_path(scene, (screenshot_handle){0xDEADBEEF12345678ull},
                                       path, &path_size) == ABI_NOT_FOUND);
        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "animation";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        actor_desc test_actor_desc;
        actor_desc_default(&test_actor_desc, sizeof test_actor_desc);
        test_actor_desc.name = "animated";
        test_actor_desc.guid = "animated";
        actor_handle actor = {0};
        CHECK(actor_create(scene, &test_actor_desc, &actor) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);

        animation_state state;
        CHECK(actor_animation_state(scene, actor, &state) == ABI_OK);
        CHECK(state.clip_count == 0);
        CHECK(state.time_seconds == 0.0);
        CHECK(state.transition_weight == 0.0f);
        CHECK(state.speed_scale == 1.0);
        CHECK(state.paused == 0);
        CHECK(state.loop == 1);
        CHECK(state.finished == 0);
        CHECK(actor_animation_state(scene, actor, NULL) == ABI_INVALID_ARGUMENT);

        uint32_t clip_count = 99;
        CHECK(actor_animation_clip_count(scene, actor, &clip_count) == ABI_OK);
        CHECK(clip_count == 0);
        animation_clip_info clip_info;
        CHECK(actor_animation_clip_info(scene, actor, 0, &clip_info) == ABI_NOT_FOUND);
        CHECK(actor_animation_clip_count(scene, actor, NULL) == ABI_INVALID_ARGUMENT);

        char text[64];
        size_t text_size = 0;
        CHECK(actor_animation_current_clip(scene, actor, NULL, &text_size) ==
              ABI_BUFFER_TOO_SMALL);
        CHECK(text_size == 1);
        text_size = sizeof text;
        CHECK(actor_animation_current_clip(scene, actor, text, &text_size) == ABI_OK);
        CHECK(strcmp(text, "") == 0);
        CHECK(actor_animation_current_clip(scene, actor, text, NULL) ==
              ABI_INVALID_ARGUMENT);
        CHECK(actor_animation_target_clip(scene, actor, text, &text_size) == ABI_OK);
        CHECK(strcmp(text, "") == 0);
        text_size = 0;
        CHECK(actor_animation_load_status(scene, actor, NULL, &text_size) ==
              ABI_BUFFER_TOO_SMALL);
        CHECK(text_size > 1);
        text_size = sizeof text;
        CHECK(actor_animation_load_status(scene, actor, text, &text_size) == ABI_OK);
        CHECK(text_size > 1 && text[0] != '\0');
        CHECK(actor_animation_load_error(scene, actor, text, &text_size) == ABI_OK);
        CHECK(strcmp(text, "") == 0);
        CHECK(actor_animation_clip_id(scene, actor, 0, text, &text_size) ==
              ABI_NOT_FOUND);
        CHECK(actor_animation_clip_name(scene, actor, 0, text, &text_size) ==
              ABI_NOT_FOUND);

        CHECK(actor_play_animation(scene, actor, NULL, 0.2f) == ABI_INVALID_ARGUMENT);
        CHECK(actor_play_animation(scene, actor, "", 0.2f) == ABI_INVALID_ARGUMENT);
        CHECK(actor_play_animation(scene, actor, "walk", -0.1f) ==
              ABI_INVALID_ARGUMENT);
        CHECK(actor_play_animation(scene, actor, "walk", 0.2f) == ABI_NOT_READY);
        CHECK(actor_pause_animation(scene, actor, 1) == ABI_NOT_READY);
        CHECK(actor_set_animation_speed(scene, actor, -1.0f) == ABI_INVALID_ARGUMENT);
        CHECK(actor_animation_load_status(scene, actor, NULL, NULL) ==
              ABI_INVALID_ARGUMENT);

        CHECK(actor_destroy(scene, actor) == ABI_OK);
        CHECK(actor_animation_state(scene, actor, &state) == ABI_NOT_FOUND);
        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "triggers";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        actor_desc target_desc;
        actor_desc_default(&target_desc, sizeof target_desc);
        target_desc.name = "trigger-target";
        target_desc.guid = "trigger-target";
        actor_handle target = {0};
        CHECK(actor_create(scene, &target_desc, &target) == ABI_OK);
        actor_desc observer_desc;
        actor_desc_default(&observer_desc, sizeof observer_desc);
        observer_desc.name = "trigger-observer";
        observer_desc.guid = "trigger-observer";
        actor_handle observer = {0};
        CHECK(actor_create(scene, &observer_desc, &observer) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);

        trigger_handle trigger = {0};
        trigger_handle invalid_trigger = {0};
        CHECK(scene_create_trigger(scene, target, 5.0f, "zone", &trigger) == ABI_OK);
        CHECK(trigger.bits != 0);
        CHECK(scene_create_trigger(scene, target, 5.0f, "zone", NULL) ==
              ABI_INVALID_ARGUMENT);
        CHECK(scene_create_trigger(scene, target, 5.0f, NULL, &invalid_trigger) ==
              ABI_INVALID_ARGUMENT);
        CHECK(scene_create_trigger(scene, target, -1.0f, "zone", &invalid_trigger) ==
              ABI_INVALID_ARGUMENT);
        CHECK(scene_create_trigger(scene, (actor_handle){0xDEADBEEF12345678ull}, 5.0f, "zone",
                                      &invalid_trigger) == ABI_NOT_FOUND);

        trigger_events_handle events = {0};
        CHECK(scene_poll_triggers(scene, observer, &events) == ABI_OK);
        CHECK(events.bits != 0);
        size_t event_count = 0;
        CHECK(trigger_events_count(events, &event_count) == ABI_OK);
        CHECK(event_count == 1);
        CHECK(trigger_events_count(events, NULL) == ABI_INVALID_ARGUMENT);

        trigger_event event;
        CHECK(trigger_events_get(events, 0, &event) == ABI_OK);
        CHECK(event.entered == 1);
        CHECK(event.id != 0);
        CHECK(trigger_events_get(events, 1, &event) == ABI_NOT_FOUND);
        CHECK(trigger_events_get(events, 0, NULL) == ABI_INVALID_ARGUMENT);

        char trigger_name[64];
        size_t trigger_name_size = 0;
        CHECK(trigger_events_name(events, 0, NULL, &trigger_name_size) ==
              ABI_BUFFER_TOO_SMALL);
        CHECK(trigger_name_size == 5);
        trigger_name_size = sizeof trigger_name;
        CHECK(trigger_events_name(events, 0, trigger_name, &trigger_name_size) == ABI_OK);
        CHECK(strcmp(trigger_name, "zone") == 0);
        CHECK(trigger_events_name(events, 1, trigger_name, &trigger_name_size) ==
              ABI_NOT_FOUND);
        char target_guid[64];
        size_t target_guid_size = sizeof target_guid;
        CHECK(trigger_events_target(events, 0, target_guid, &target_guid_size) == ABI_OK);
        CHECK(strcmp(target_guid, "trigger-target") == 0);
        CHECK(trigger_events_target(events, 1, target_guid, &target_guid_size) ==
              ABI_NOT_FOUND);
        CHECK(trigger_events_release(events) == ABI_OK);
        CHECK(trigger_events_release(events) == ABI_NOT_FOUND);
        CHECK(trigger_events_release((trigger_events_handle){0}) == ABI_INVALID_ARGUMENT);
        CHECK(trigger_events_count(events, &event_count) == ABI_NOT_FOUND);

        CHECK(scene_poll_triggers(scene, observer, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(scene_poll_triggers(scene, (actor_handle){0xDEADBEEF12345678ull}, &events) ==
              ABI_NOT_FOUND);
        CHECK(scene_poll_triggers(scene, observer, &events) == ABI_OK);
        CHECK(events.bits != 0);
        CHECK(trigger_events_count(events, &event_count) == ABI_OK);
        CHECK(event_count == 0);
        CHECK(trigger_events_release(events) == ABI_OK);

        CHECK(scene_destroy_trigger(scene, trigger) == ABI_OK);
        CHECK(scene_destroy_trigger(scene, trigger) == ABI_NOT_FOUND);
        CHECK(scene_destroy_trigger(scene, (trigger_handle){0}) == ABI_INVALID_ARGUMENT);
        CHECK(actor_destroy(scene, target) == ABI_OK);
        CHECK(actor_destroy(scene, observer) == ABI_OK);
        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "trigger-snapshot";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        actor_desc target_desc;
        actor_desc_default(&target_desc, sizeof target_desc);
        target_desc.name = "snapshot-target";
        target_desc.guid = "snapshot-target";
        actor_handle target = {0};
        CHECK(actor_create(scene, &target_desc, &target) == ABI_OK);
        actor_desc observer_desc;
        actor_desc_default(&observer_desc, sizeof observer_desc);
        observer_desc.name = "snapshot-observer";
        actor_handle observer = {0};
        CHECK(actor_create(scene, &observer_desc, &observer) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);

        trigger_handle trigger = {0};
        CHECK(scene_create_trigger(scene, target, 5.0f, "snapshot-zone", &trigger) ==
              ABI_OK);
        trigger_events_handle events = {0};
        CHECK(scene_poll_triggers(scene, observer, &events) == ABI_OK);
        size_t event_count = 0;
        CHECK(trigger_events_count(events, &event_count) == ABI_OK);
        CHECK(event_count == 1);

        CHECK(actor_destroy(scene, target) == ABI_OK);
        CHECK(actor_destroy(scene, observer) == ABI_OK);
        CHECK(scene_destroy(scene) == ABI_OK);

        CHECK(trigger_events_count(events, &event_count) == ABI_OK);
        CHECK(event_count == 1);
        trigger_event event;
        CHECK(trigger_events_get(events, 0, &event) == ABI_OK);
        CHECK(event.entered == 1);
        char name[32];
        size_t name_size = sizeof name;
        CHECK(trigger_events_name(events, 0, name, &name_size) == ABI_OK);
        CHECK(strcmp(name, "snapshot-zone") == 0);
        char target_guid[32];
        size_t target_guid_size = sizeof target_guid;
        CHECK(trigger_events_target(events, 0, target_guid, &target_guid_size) == ABI_OK);
        CHECK(strcmp(target_guid, "snapshot-target") == 0);
        CHECK(trigger_events_release(events) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "materials";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        material_override override_row;
        material_override_default(&override_row);
        override_row.name = "Body";
        override_row.has_metallic = 1;
        override_row.metallic = 0.75f;
        override_row.has_roughness = 1;
        override_row.roughness = 0.25f;

        actor_desc test_actor_desc;
        actor_desc_default(&test_actor_desc, sizeof test_actor_desc);
        test_actor_desc.name = "material-actor";
        test_actor_desc.has_appearance = 1;
        test_actor_desc.appearance.base_color.has_constant = 1;
        test_actor_desc.appearance.base_color.constant = (vec3){0.1f, 0.2f, 0.3f};
        test_actor_desc.materials = &override_row;
        test_actor_desc.material_count = 1;
        actor_handle actor = {0};
        CHECK(actor_create(scene, &test_actor_desc, &actor) == ABI_OK);

        uint32_t material_count = 0;
        CHECK(actor_material_count(scene, actor, &material_count) == ABI_OK);
        CHECK(material_count == 1);
        CHECK(actor_material_count(scene, actor, NULL) == ABI_INVALID_ARGUMENT);

        char material_name[32];
        size_t material_name_size = 0;
        CHECK(actor_material_name(scene, actor, 0, NULL, &material_name_size) ==
              ABI_BUFFER_TOO_SMALL);
        CHECK(material_name_size == 5);
        material_name_size = sizeof material_name;
        CHECK(actor_material_name(scene, actor, 0, material_name,
                                     &material_name_size) == ABI_OK);
        CHECK(strcmp(material_name, "Body") == 0);
        CHECK(actor_material_name(scene, actor, 1, material_name,
                                     &material_name_size) == ABI_NOT_FOUND);

        material_state test_material_state;
        CHECK(actor_material_get(scene, actor, 0, &test_material_state) == ABI_OK);
        CHECK(nearf(test_material_state.metallic, 0.75f));
        CHECK(nearf(test_material_state.roughness, 0.25f));
        CHECK(actor_material_get(scene, actor, 1, &test_material_state) == ABI_NOT_FOUND);
        CHECK(actor_material_get(scene, actor, 0, NULL) == ABI_INVALID_ARGUMENT);

        material_override observed;
        memset(&observed, 0xA5, sizeof observed);
        CHECK(actor_material_override_get(scene, actor, 0, &observed) == ABI_OK);
        CHECK(observed.name == NULL);
        CHECK(observed.has_metallic == 1);
        CHECK(nearf(observed.metallic, 0.75f));
        CHECK(observed.has_roughness == 1);
        CHECK(nearf(observed.roughness, 0.25f));
        CHECK(actor_material_override_get(scene, actor, 1, &observed) ==
              ABI_NOT_FOUND);
        material_name_size = sizeof material_name;
        CHECK(actor_material_override_name(scene, actor, 0, material_name,
                                              &material_name_size) == ABI_OK);
        CHECK(strcmp(material_name, "Body") == 0);
        CHECK(actor_material_override_name(scene, actor, 1, material_name,
                                              &material_name_size) == ABI_NOT_FOUND);

        material_override replacement;
        material_override_default(&replacement);
        replacement.name = "New";
        replacement.has_base_color = 1;
        replacement.base_color = (color4){1.0f, 0.0f, 0.0f, 1.0f};
        replacement.has_unlit = 1;
        replacement.unlit = 1;
        CHECK(actor_set_material_overrides(scene, actor, &replacement, 1) == ABI_OK);
        CHECK(actor_material_count(scene, actor, &material_count) == ABI_OK);
        CHECK(material_count == 1);
        CHECK(actor_material_get(scene, actor, 0, &test_material_state) == ABI_OK);
        CHECK(nearf(test_material_state.base_color.r, 1.0f));
        CHECK(nearf(test_material_state.base_color.g, 0.0f));
        CHECK(test_material_state.unlit == 1);
        material_name_size = sizeof material_name;
        CHECK(actor_material_override_name(scene, actor, 0, material_name,
                                              &material_name_size) == ABI_OK);
        CHECK(strcmp(material_name, "New") == 0);

        material_override invalid_row;
        material_override_default(&invalid_row);
        invalid_row.name = NULL;
        CHECK(actor_set_material_overrides(scene, actor, &invalid_row, 1) ==
              ABI_INVALID_ARGUMENT);
        CHECK(actor_set_material_overrides(scene, actor, NULL, 1) ==
              ABI_INVALID_ARGUMENT);
        CHECK(actor_set_material_overrides(scene, actor, NULL, 0) == ABI_OK);
        CHECK(actor_material_count(scene, actor, &material_count) == ABI_OK);
        CHECK(material_count == 0);

        actor_desc invalid_material_desc;
        actor_desc_default(&invalid_material_desc, sizeof invalid_material_desc);
        invalid_material_desc.name = "invalid-material";
        invalid_material_desc.materials = &invalid_row;
        invalid_material_desc.material_count = 1;
        actor_handle invalid_actor = {0};
        CHECK(actor_create(scene, &invalid_material_desc, &invalid_actor) ==
              ABI_INVALID_ARGUMENT);

        actor_desc invalid_appearance_desc;
        actor_desc_default(&invalid_appearance_desc, sizeof invalid_appearance_desc);
        invalid_appearance_desc.name = "invalid-appearance";
        invalid_appearance_desc.has_appearance = 1;
        invalid_appearance_desc.appearance.material = NULL;
        CHECK(actor_create(scene, &invalid_appearance_desc, &invalid_actor) ==
              ABI_INVALID_ARGUMENT);

        actor_desc invalid_texture_desc;
        actor_desc_default(&invalid_texture_desc, sizeof invalid_texture_desc);
        invalid_texture_desc.name = "invalid-texture";
        invalid_texture_desc.has_appearance = 1;
        invalid_texture_desc.appearance.has_normal = 1;
        invalid_texture_desc.appearance.normal.path = NULL;
        CHECK(actor_create(scene, &invalid_texture_desc, &invalid_actor) ==
              ABI_INVALID_ARGUMENT);

        const size_t pre_material_size = offsetof(actor_desc, materials);
        actor_desc legacy_desc;
        memset(&legacy_desc, 0xA5, sizeof legacy_desc);
        actor_desc_default(&legacy_desc, pre_material_size);
        legacy_desc.name = "legacy-material-actor";
        legacy_desc.materials = (const material_override*)1;
        legacy_desc.material_count = 3;
        legacy_desc.has_appearance = 1;
        legacy_desc.appearance.material = NULL;
        actor_handle legacy_actor = {0};
        CHECK(actor_create(scene, &legacy_desc, &legacy_actor) == ABI_OK);
        CHECK(actor_material_count(scene, legacy_actor, &material_count) == ABI_OK);
        CHECK(material_count == 0);

        CHECK(actor_destroy(scene, actor) == ABI_OK);
        CHECK(actor_destroy(scene, legacy_actor) == ABI_OK);
        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "cameras";
        scene_handle scene = {0};
        CHECK(scene_create(&sd, &scene) == ABI_OK);

        camera_desc cd;
        camera_desc_default(&cd, sizeof cd);
        cd.pose.position.x = 10.0f;
        cd.pose.position.y = 20.0f;
        cd.pose.position.z = 30.0f;
        cd.pose.forward.x = 0.0f;
        cd.pose.forward.y = 0.0f;
        cd.pose.forward.z = -1.0f;
        cd.pose.fov = 60.0f;
        cd.view.open = 1;
        cd.view.width = 1280;
        cd.view.height = 720;
        cd.projection.near_plane = 0.05f;
        cd.projection.far_plane = 500.0f;
        {
            camera_desc bad_camera_desc;
            camera_desc_default(&bad_camera_desc, sizeof bad_camera_desc);
            bad_camera_desc.header.version = 0;
            camera_handle bad_camera = {0};
            CHECK(camera_create(scene, &bad_camera_desc, &bad_camera) ==
                  ABI_INVALID_ARGUMENT);
        }

        camera_handle camera = {0};
        CHECK(camera_create(scene, NULL, &camera) == ABI_INVALID_ARGUMENT);
        CHECK(camera_create(scene, &cd, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(camera_create(scene, &cd, &camera) == ABI_OK);
        CHECK(camera.bits != 0);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);

        pose_data pose;
        CHECK(camera_get_pose(scene, camera, &pose) == ABI_OK);
        CHECK(pose.position.x == 10.0f && pose.position.y == 20.0f &&
              pose.position.z == 30.0f);
        CHECK(pose.forward.z == -1.0f);
        CHECK(pose.fov == 60.0f);
        pose.position.x = -1.0f;
        CHECK(camera_set_pose(scene, camera, &pose) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(camera_get_pose(scene, camera, &pose) == ABI_OK);
        CHECK(pose.position.x == -1.0f);

        view_data view;
        CHECK(camera_get_view(scene, camera, &view) == ABI_OK);
        CHECK(view.open == 1);
        CHECK(view.width == 1280 && view.height == 720);
        view.open = 0;
        view.width = 800;
        view.height = 600;
        CHECK(camera_set_view(scene, camera, &view) == ABI_OK);
        CHECK(camera_get_view(scene, camera, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(camera_set_view(scene, camera, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(camera_get_view(scene, camera, &view) == ABI_OK);
        CHECK(view.open == 0);
        CHECK(view.width == 800 && view.height == 600);

        projection_data projection;
        CHECK(camera_get_projection(scene, camera, &projection) == ABI_OK);
        CHECK(projection.near_plane == 0.05f);
        CHECK(projection.far_plane == 500.0f);
        CHECK(projection.mirrored == 0);
        projection.mirrored = 1;
        projection.near_plane = 0.2f;
        CHECK(camera_set_projection(scene, camera, &projection) == ABI_OK);
        CHECK(camera_get_projection(scene, camera, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(camera_set_projection(scene, camera, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(camera_get_projection(scene, camera, &projection) == ABI_OK);
        CHECK(projection.mirrored == 1);
        CHECK(projection.near_plane == 0.2f);

        char vision_buffer[64];
        size_t vision_size = 0;
        CHECK(camera_vision_render_mode(scene, camera, NULL, &vision_size) ==
              ABI_BUFFER_TOO_SMALL);
        CHECK(vision_size == sizeof "restir");
        vision_size = sizeof vision_buffer;
        CHECK(camera_vision_render_mode(scene, camera, vision_buffer, &vision_size) ==
              ABI_OK);
        CHECK(strcmp(vision_buffer, "restir") == 0);
        vision_size = sizeof vision_buffer;
        CHECK(camera_vision_denoiser(scene, camera, vision_buffer, &vision_size) ==
              ABI_OK);
        CHECK(strcmp(vision_buffer, "relax") == 0);
        uint8_t denoise = 0xFF;
        CHECK(camera_vision_denoise(scene, camera, &denoise) == ABI_OK);

        vision_settings vision;
        vision_settings_default(&vision);
        vision.render_mode = "restir";
        vision.denoiser = "reblur";
        vision.denoise = 1;
        CHECK(camera_set_vision(scene, camera, &vision) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        vision_size = sizeof vision_buffer;
        CHECK(camera_vision_render_mode(scene, camera, vision_buffer, &vision_size) ==
              ABI_OK);
        CHECK(strcmp(vision_buffer, "restir") == 0);
        vision_size = sizeof vision_buffer;
        CHECK(camera_vision_denoiser(scene, camera, vision_buffer, &vision_size) ==
              ABI_OK);
        CHECK(strcmp(vision_buffer, "reblur") == 0);
        CHECK(camera_vision_denoise(scene, camera, &denoise) == ABI_OK);
        CHECK(denoise == 1);
        reflection_value preserve_vision = {0};
        CHECK(camera_set_vision_with_overrides(scene, camera, &vision, &preserve_vision, &preserve_vision) == ABI_OK);
        CHECK(camera_set_vision(scene, camera, NULL) == ABI_INVALID_ARGUMENT);
        CHECK(camera_vision_denoise(scene, camera, NULL) == ABI_INVALID_ARGUMENT);

        CHECK(scene_set_active_camera(scene, camera) == ABI_OK);
        CHECK(scene_set_active_camera(scene, (camera_handle){0}) == ABI_INVALID_ARGUMENT);

        CHECK(camera_destroy(scene, camera) == ABI_OK);
        CHECK(engine_tick(0.0) == ABI_OK);
        CHECK(camera_get_pose(scene, camera, &pose) == ABI_NOT_FOUND);
        CHECK(scene_set_active_camera(scene, camera) == ABI_NOT_FOUND);

        CHECK(scene_destroy(scene) == ABI_OK);
    }

    {
        scene_desc sd;
        scene_desc_default(&sd, sizeof sd);
        sd.name = "scope-a";
        scene_handle scope_a = {0};
        CHECK(scene_create(&sd, &scope_a) == ABI_OK);
        sd.name = "scope-b";
        scene_handle scope_b = {0};
        CHECK(scene_create(&sd, &scope_b) == ABI_OK);

        actor_desc ad;
        actor_desc_default(&ad, sizeof ad);
        ad.name = "actor-a";
        actor_handle actor_a = {0};
        CHECK(actor_create(scope_a, &ad, &actor_a) == ABI_OK);
        ad.name = "actor-b";
        actor_handle actor_b = {0};
        CHECK(actor_create(scope_b, &ad, &actor_b) == ABI_OK);
        CHECK(actor_a.bits != actor_b.bits);
        transform_data transform;
        CHECK(actor_get_transform(scope_b, actor_a, &transform) == ABI_NOT_FOUND);
        CHECK(actor_get_transform(scope_a, actor_b, &transform) == ABI_NOT_FOUND);

        camera_desc cd;
        camera_desc_default(&cd, sizeof cd);
        camera_handle camera_a = {0};
        camera_handle camera_b = {0};
        CHECK(camera_create(scope_a, &cd, &camera_a) == ABI_OK);
        CHECK(camera_create(scope_b, &cd, &camera_b) == ABI_OK);
        CHECK(camera_a.bits != camera_b.bits);
        pose_data pose;
        CHECK(camera_get_pose(scope_b, camera_a, &pose) == ABI_NOT_FOUND);
        CHECK(camera_get_pose(scope_a, camera_b, &pose) == ABI_NOT_FOUND);
        CHECK(scene_set_active_camera(scope_a, camera_b) == ABI_NOT_FOUND);

        trigger_handle scope_trigger = {0};
        CHECK(scene_create_trigger(scope_a, actor_a, 5.0f, "scope-zone", &scope_trigger) ==
              ABI_OK);
        CHECK(scene_destroy_trigger(scope_b, scope_trigger) == ABI_NOT_FOUND);
        CHECK(scene_destroy_trigger(scope_a, scope_trigger) == ABI_OK);

        geometry_desc geometry;
        geometry_desc_default(&geometry, sizeof geometry);
        model_handle garbage = {0xDEADBEEF12345678ull};
        asset_state state = 0;
        CHECK(model_state(scope_a, garbage, &state) == ABI_NOT_FOUND);
        {
            actor_desc bad_geometry_actor;
            actor_desc_default(&bad_geometry_actor, sizeof bad_geometry_actor);
            bad_geometry_actor.name = "bad-geometry";
            bad_geometry_actor.has_geometry = 1;
            bad_geometry_actor.geometry.model_handle = garbage;
            actor_handle bad_actor = {0};
            CHECK(actor_create(scope_a, &bad_geometry_actor, &bad_actor) == ABI_NOT_FOUND);
        }
        if (g_model_path != NULL) {
            model_handle model_a = {0};
            model_handle model_b = {0};
            CHECK(model_import(scope_a, g_model_path, &geometry, &model_a) == ABI_OK);
            CHECK(model_import(scope_b, g_model_path, &geometry, &model_b) == ABI_OK);
            CHECK(model_a.bits != model_b.bits);
            CHECK(model_state(scope_b, model_a, &state) == ABI_NOT_FOUND);
            CHECK(model_state(scope_a, model_b, &state) == ABI_NOT_FOUND);
            geometry_desc reused_geometry = geometry;
            reused_geometry.model_handle = model_a;
            actor_desc reuse_desc;
            actor_desc_default(&reuse_desc, sizeof reuse_desc);
            reuse_desc.name = "reused-model-actor";
            reuse_desc.guid = "reused-model-actor";
            reuse_desc.has_geometry = 1;
            reuse_desc.geometry = reused_geometry;
            actor_handle reused_actor = {0};
            CHECK(actor_create(scope_a, &reuse_desc, &reused_actor) == ABI_OK);
            CHECK(actor_destroy(scope_a, reused_actor) == ABI_OK);
            CHECK(model_release(scope_a, model_a) == ABI_OK);
            CHECK(model_state(scope_a, model_a, &state) == ABI_NOT_FOUND);
            CHECK(model_state(scope_b, model_b, &state) == ABI_OK);
        }

        CHECK(actor_destroy(scope_a, actor_a) == ABI_OK);
        CHECK(actor_destroy(scope_b, actor_b) == ABI_OK);
        CHECK(camera_destroy(scope_a, camera_a) == ABI_OK);
        CHECK(camera_destroy(scope_b, camera_b) == ABI_OK);
        CHECK(scene_destroy(scope_a) == ABI_OK);
        CHECK(scene_destroy(scope_b) == ABI_OK);
    }

    scene_desc live_desc;
    scene_desc_default(&live_desc, sizeof live_desc);
    live_desc.name = "live-until-shutdown";
    scene_handle live_scene = {0};
    CHECK(scene_create(&live_desc, &live_scene) == ABI_OK);

    actor_desc live_target_desc;
    actor_desc_default(&live_target_desc, sizeof live_target_desc);
    live_target_desc.name = "live-trigger-target";
    live_target_desc.guid = "live-trigger-target";
    actor_handle live_target = {0};
    CHECK(actor_create(live_scene, &live_target_desc, &live_target) == ABI_OK);
    actor_desc live_observer_desc;
    actor_desc_default(&live_observer_desc, sizeof live_observer_desc);
    live_observer_desc.name = "live-trigger-observer";
    actor_handle live_observer = {0};
    CHECK(actor_create(live_scene, &live_observer_desc, &live_observer) == ABI_OK);
    CHECK(engine_tick(0.0) == ABI_OK);
    CHECK(engine_tick(0.0) == ABI_OK);
    CHECK(engine_tick(0.0) == ABI_OK);
    CHECK(engine_tick(0.0) == ABI_OK);
    trigger_handle live_trigger = {0};
    CHECK(scene_create_trigger(live_scene, live_target, 5.0f, "live-zone",
                                  &live_trigger) == ABI_OK);
    trigger_events_handle live_events = {0};
    CHECK(scene_poll_triggers(live_scene, live_observer, &live_events) == ABI_OK);
    size_t live_event_count = 0;
    CHECK(trigger_events_count(live_events, &live_event_count) == ABI_OK);
    CHECK(live_event_count == 1);

    engine_request_exit();
    CHECK(engine_should_exit() == 1);
    CHECK(engine_shutdown() == ABI_OK);
    const reflection_snapshot* stopped = NULL;
    CHECK(api->acquire_snapshot(&stopped) == ABI_OK);
    CHECK(!find_function(stopped, "engine.scenes"));
    api->release_snapshot(stopped);
    CHECK(engine_initialized() == 0);
    CHECK(engine_should_exit() == 1);
    {
        size_t remaining = 99;
        CHECK(engine_scene_count(&remaining) == ABI_OK);
        CHECK(remaining == 0);
        char shutdown_name[16];
        size_t shutdown_size = sizeof shutdown_name;
        CHECK(scene_name(live_scene, shutdown_name, &shutdown_size) == ABI_NOT_FOUND);
        size_t shutdown_events = 99;
        CHECK(trigger_events_count(live_events, &shutdown_events) == ABI_NOT_FOUND);
        CHECK(trigger_events_release(live_events) == ABI_NOT_FOUND);
    }
    CHECK(engine_flush() == ABI_SHUTTING_DOWN);
    CHECK(engine_initialize(&desc) == ABI_UNSUPPORTED);

    if (failures != 0) {
        fprintf(stderr, "SdkCApiTests: %d failure(s)\n", failures);
        return 1;
    }
    printf("SdkCApiTests: all checks passed\n");
    return 0;
}
