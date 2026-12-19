#include <CoronaEngineC.h>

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

_Static_assert(sizeof(ce_header) == 8, "ce_header must be two uint32_t fields");
_Static_assert(sizeof(ce_scene) == 8, "ce_scene must be one uint64_t");
_Static_assert(sizeof(ce_actor) == 8, "ce_actor must be one uint64_t");
_Static_assert(sizeof(ce_camera) == 8, "ce_camera must be one uint64_t");
_Static_assert(sizeof(ce_model) == 8, "ce_model must be one uint64_t");
_Static_assert(sizeof(ce_sound) == 8, "ce_sound must be one uint64_t");
_Static_assert(sizeof(ce_screenshot) == 8, "ce_screenshot must be one uint64_t");
_Static_assert(sizeof(ce_trigger) == 8, "ce_trigger must be one uint64_t");
_Static_assert(sizeof(ce_trigger_events) == 8, "ce_trigger_events must be one uint64_t");
_Static_assert(sizeof(ce_engine_desc) == 16, "engine descriptor shape changed");
_Static_assert(sizeof(ce_scene_desc) == 16, "scene descriptor shape changed");
_Static_assert(sizeof(ce_geometry_desc) == 32, "geometry descriptor shape changed");
_Static_assert(offsetof(ce_actor_desc, has_mechanics) == 96,
               "Phase 2A append offset changed");
_Static_assert(offsetof(ce_actor_desc, materials) == 136,
               "Phase 2C append offset changed");
_Static_assert(offsetof(ce_actor_desc, material_count) == 144,
               "material_count offset changed");
_Static_assert(offsetof(ce_actor_desc, has_appearance) == 152,
               "has_appearance offset changed");
_Static_assert(offsetof(ce_actor_desc, appearance) == 160,
               "appearance offset changed");
_Static_assert(sizeof(ce_actor_desc) == 1128, "actor descriptor shape changed");
_Static_assert(offsetof(ce_actor_desc, name) == 8, "actor name offset changed");
_Static_assert(offsetof(ce_actor_desc, transform) == 24, "actor transform offset changed");
_Static_assert(offsetof(ce_actor_desc, visible) == 60, "actor visibility offset changed");
_Static_assert(offsetof(ce_actor_desc, geometry) == 64, "actor geometry offset changed");
_Static_assert(sizeof(ce_mechanics_desc) == 32, "mechanics descriptor shape changed");
_Static_assert(sizeof(ce_mechanics_state) == 24, "mechanics state shape changed");
_Static_assert(sizeof(ce_move_input) == 24, "move input shape changed");
_Static_assert(sizeof(ce_move_state) == 48, "move state shape changed");
_Static_assert(sizeof(ce_environment_desc) == 52, "environment shape changed");
_Static_assert(sizeof(ce_mat4) == 64, "matrix shape changed");
_Static_assert(sizeof(ce_vision_settings) == 24, "vision settings shape changed");
_Static_assert(sizeof(ce_material_texture) == 88, "material texture shape changed");
_Static_assert(sizeof(ce_material_slot) == 120, "material slot shape changed");
_Static_assert(sizeof(ce_principled_desc) == 968, "principled descriptor shape changed");
_Static_assert(sizeof(ce_material_override) == 152, "material override shape changed");
_Static_assert(sizeof(ce_material_state) == 84, "material state shape changed");
_Static_assert(offsetof(ce_material_state, metallic) == 40, "material metallic offset changed");
_Static_assert(offsetof(ce_material_state, double_sided) == 81,
               "material double_sided offset changed");
_Static_assert(offsetof(ce_material_override, metallic) == 72,
               "material override metallic offset changed");
_Static_assert(sizeof(ce_animation_state) == 40, "animation state shape changed");
_Static_assert(offsetof(ce_animation_state, time_seconds) == 8,
               "animation time offset changed");
_Static_assert(offsetof(ce_animation_state, paused) == 32,
               "animation paused offset changed");
_Static_assert(sizeof(ce_animation_clip_info) == 8, "animation clip shape changed");
_Static_assert(sizeof(ce_trigger_event) == 16, "trigger event shape changed");
_Static_assert(offsetof(ce_trigger_event, entered) == 8, "trigger event entered offset changed");

static void test_defaults(void) {
    ce_engine_desc engine;
    memset(&engine, 0xA5, sizeof engine);
    ce_engine_desc_default(&engine, sizeof engine);
    CHECK(engine.header.size == sizeof engine);
    CHECK(engine.header.version == CE_STRUCT_VERSION);
    CHECK(engine.systems == CE_SYSTEMS_SCENE);
    CHECK(engine.tick_rate == 120);

    ce_scene_desc scene;
    memset(&scene, 0xA5, sizeof scene);
    ce_scene_desc_default(&scene, sizeof scene);
    CHECK(scene.header.size == sizeof scene);
    CHECK(scene.name != NULL);
    CHECK(strcmp(scene.name, "") == 0);

    ce_geometry_desc geometry;
    memset(&geometry, 0xA5, sizeof geometry);
    ce_geometry_desc_default(&geometry, sizeof geometry);
    CHECK(geometry.header.size == sizeof geometry);
    CHECK(geometry.model != NULL);
    CHECK(strcmp(geometry.model, "") == 0);
    CHECK(geometry.model_handle.bits == 0);
    CHECK(geometry.import_flags == 0);
    CHECK(geometry.scale == 1.0f);

    ce_actor_desc actor;
    memset(&actor, 0xA5, sizeof actor);
    ce_actor_desc_default(&actor, sizeof actor);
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
    CHECK(actor.mechanics.body == CE_BODY_DYNAMIC);
    CHECK(actor.materials == NULL);
    CHECK(actor.material_count == 0);
    CHECK(actor.has_appearance == 0);
    CHECK(actor.appearance.material != NULL &&
          strcmp(actor.appearance.material, "*") == 0);

    ce_camera_desc camera;
    memset(&camera, 0xA5, sizeof camera);
    ce_camera_desc_default(&camera, sizeof camera);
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

    ce_mechanics_desc mechanics_desc;
    memset(&mechanics_desc, 0xA5, sizeof mechanics_desc);
    ce_mechanics_desc_default(&mechanics_desc, sizeof mechanics_desc);
    CHECK(mechanics_desc.header.size == sizeof mechanics_desc);
    CHECK(mechanics_desc.header.version == CE_STRUCT_VERSION);
    CHECK(mechanics_desc.body == CE_BODY_DYNAMIC);
    CHECK(mechanics_desc.mass == 1.0f);
    CHECK(mechanics_desc.restitution == 0.8f);
    CHECK(mechanics_desc.damping == 0.99f);
    CHECK(mechanics_desc.lock_linear[0] == 0 && mechanics_desc.lock_linear[2] == 0);
    CHECK(mechanics_desc.lock_angular[0] == 0 && mechanics_desc.lock_angular[2] == 0);

    ce_mechanics_state mechanics_state;
    memset(&mechanics_state, 0xA5, sizeof mechanics_state);
    ce_mechanics_state_default(&mechanics_state);
    CHECK(mechanics_state.body == CE_BODY_DYNAMIC);
    CHECK(mechanics_state.mass == 1.0f);
    CHECK(mechanics_state.restitution == 0.8f);
    CHECK(mechanics_state.damping == 0.99f);
    CHECK(mechanics_state.lock_linear[0] == 0 && mechanics_state.lock_angular[2] == 0);

    ce_move_input move_input;
    memset(&move_input, 0xA5, sizeof move_input);
    ce_move_input_default(&move_input);
    CHECK(move_input.dt == 1.0f / 60.0f);
    CHECK(move_input.jump == 0 && move_input.turn == 0);
    CHECK(move_input.facing == 0.0f);
    CHECK(move_input.velocity.x == 0.0f);

    ce_environment_desc environment;
    memset(&environment, 0xA5, sizeof environment);
    ce_environment_desc_default(&environment, sizeof environment);
    CHECK(environment.header.size == sizeof environment);
    CHECK(environment.header.version == CE_STRUCT_VERSION);
    CHECK(environment.sun_direction.y == 1.0f);
    CHECK(environment.sun_intensity == 200.0f);
    CHECK(environment.sky_intensity == 300.0f);
    CHECK(environment.gravity.y == -9.8f);
    CHECK(environment.floor_y == 0.0f);
    CHECK(environment.floor_restitution == 0.6f);
    CHECK(environment.fixed_dt == 1.0f / 60.0f);

    ce_mat4 identity;
    memset(&identity, 0xA5, sizeof identity);
    ce_mat4_identity(&identity);
    CHECK(identity.m[0] == 1.0f && identity.m[5] == 1.0f && identity.m[10] == 1.0f &&
          identity.m[15] == 1.0f);
    CHECK(identity.m[1] == 0.0f && identity.m[12] == 0.0f);

    ce_vision_settings vision_defaults;
    memset(&vision_defaults, 0xA5, sizeof vision_defaults);
    ce_vision_settings_default(&vision_defaults);
    CHECK(vision_defaults.render_mode != NULL);
    CHECK(strcmp(vision_defaults.render_mode, "path_tracing") == 0);
    CHECK(vision_defaults.denoiser != NULL);
    CHECK(strcmp(vision_defaults.denoiser, "scene") == 0);
    CHECK(vision_defaults.denoise == 0);

    ce_sound_desc sound_defaults;
    memset(&sound_defaults, 0xA5, sizeof sound_defaults);
    ce_sound_desc_default(&sound_defaults, sizeof sound_defaults);
    CHECK(sound_defaults.header.size == sizeof sound_defaults);
    CHECK(sound_defaults.header.version == CE_STRUCT_VERSION);
    CHECK(sound_defaults.path != NULL && strcmp(sound_defaults.path, "") == 0);
    CHECK(sound_defaults.volume == 1.0f);
    CHECK(sound_defaults.loop == 0);
    CHECK(sound_defaults.source.bits == 0);

    ce_screenshot_desc screenshot_defaults;
    memset(&screenshot_defaults, 0xA5, sizeof screenshot_defaults);
    ce_screenshot_desc_default(&screenshot_defaults, sizeof screenshot_defaults);
    CHECK(screenshot_defaults.header.size == sizeof screenshot_defaults);
    CHECK(screenshot_defaults.header.version == CE_STRUCT_VERSION);
    CHECK(screenshot_defaults.path != NULL &&
          strcmp(screenshot_defaults.path, "") == 0);
    CHECK(screenshot_defaults.camera.bits == 0);
    CHECK(screenshot_defaults.render_frames == 0);
    CHECK(screenshot_defaults.warmup_frames == 0);
    CHECK(screenshot_defaults.timings_path != NULL &&
          strcmp(screenshot_defaults.timings_path, "") == 0);

    ce_material_texture texture_defaults;
    memset(&texture_defaults, 0xA5, sizeof texture_defaults);
    ce_material_texture_default(&texture_defaults);
    CHECK(texture_defaults.path != NULL && strcmp(texture_defaults.path, "") == 0);
    CHECK(texture_defaults.encoding != NULL &&
          strcmp(texture_defaults.encoding, "srgb") == 0);
    CHECK(texture_defaults.has_resource_id == 0);
    CHECK(texture_defaults.uv[0] == 1.0f && texture_defaults.uv[4] == 1.0f &&
          texture_defaults.uv[8] == 1.0f);
    CHECK(texture_defaults.wrap != NULL && strcmp(texture_defaults.wrap, "repeat") == 0);
    CHECK(texture_defaults.filter != NULL &&
          strcmp(texture_defaults.filter, "bilinear") == 0);

    ce_material_slot slot_defaults;
    memset(&slot_defaults, 0xA5, sizeof slot_defaults);
    ce_material_slot_default(&slot_defaults);
    CHECK(slot_defaults.has_constant == 0);
    CHECK(slot_defaults.has_texture == 0);
    CHECK(slot_defaults.texture_sqrt == 0);

    ce_principled_desc appearance_defaults;
    memset(&appearance_defaults, 0xA5, sizeof appearance_defaults);
    ce_principled_desc_default(&appearance_defaults);
    CHECK(appearance_defaults.material != NULL &&
          strcmp(appearance_defaults.material, "*") == 0);
    CHECK(appearance_defaults.has_index == 0);
    CHECK(appearance_defaults.base_color.has_constant == 0);
    CHECK(appearance_defaults.base_color.has_texture == 0);
    CHECK(appearance_defaults.has_normal == 0);
    CHECK(appearance_defaults.has_emission == 0);
    CHECK(appearance_defaults.two_sided == 0);

    ce_material_override override_defaults;
    memset(&override_defaults, 0xA5, sizeof override_defaults);
    ce_material_override_default(&override_defaults);
    CHECK(override_defaults.name != NULL &&
          strcmp(override_defaults.name, "*") == 0);
    CHECK(override_defaults.has_metallic == 0);
    CHECK(override_defaults.has_roughness == 0);
    CHECK(override_defaults.has_unlit == 0);
    CHECK(override_defaults.has_double_sided == 0);

    /* A caller built against an older, smaller descriptor must not be
       overwritten past the size it passed. */
    ce_actor_desc partial;
    memset(&partial, 0xA5, sizeof partial);
    const size_t partial_size = offsetof(ce_actor_desc, geometry);
    ce_actor_desc_default(&partial, partial_size);
    CHECK(partial.header.size == partial_size);
    CHECK(partial.header.version == CE_STRUCT_VERSION);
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

int main(int argc, char** argv) {
    if (argc > 1) g_model_path = argv[1];
    g_self_path = argv[0];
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
    ce_engine_desc_default(&desc, sizeof desc);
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
    bad = desc;
    bad.systems = CE_SYSTEM_UI; /* the C ABI exposes the scene SDK only */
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
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "main";
        {
            ce_scene_desc bad_desc;
            ce_scene_desc_default(&bad_desc, sizeof bad_desc);
            bad_desc.name = "bad";
            bad_desc.header.version = CE_STRUCT_VERSION + 1;
            ce_scene bad_scene = {0};
            CHECK(ce_scene_create(&bad_desc, &bad_scene) == CE_UNSUPPORTED);
            CHECK(bad_scene.bits == 0);

            ce_scene_desc_default(&bad_desc, sizeof bad_desc);
            bad_desc.name = "bad";
            bad_desc.header.version = 0;
            CHECK(ce_scene_create(&bad_desc, &bad_scene) == CE_INVALID_ARGUMENT);

            ce_scene_desc_default(&bad_desc, sizeof bad_desc);
            bad_desc.name = "bad";
            bad_desc.header.size = sizeof(ce_header);
            CHECK(ce_scene_create(&bad_desc, &bad_scene) == CE_INVALID_ARGUMENT);

            struct {
                ce_scene_desc desc;
                unsigned char extra[16];
            } large;
            memset(&large, 0xA5, sizeof large);
            ce_scene_desc_default(&large.desc, sizeof large.desc);
            large.desc.name = "large";
            large.desc.header.size = sizeof large;
            ce_scene large_scene = {0};
            CHECK(ce_scene_create(&large.desc, &large_scene) == CE_OK);
            CHECK(ce_scene_destroy(large_scene) == CE_OK);
        }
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
        char exact[6];
        memset(exact, 0x7F, sizeof exact);
        size_t exact_size = 5;
        CHECK(ce_scene_name(scene, exact, &exact_size) == CE_OK);
        CHECK(exact_size == 5);
        CHECK(memcmp(exact, "main", 5) == 0);
        CHECK(exact[5] == 0x7F);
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

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "actors";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        {
            ce_actor_desc bad_actor_desc;
            ce_actor_desc_default(&bad_actor_desc, sizeof bad_actor_desc);
            bad_actor_desc.name = "bad";
            bad_actor_desc.header.version = CE_STRUCT_VERSION + 1;
            ce_actor bad_actor = {0};
            CHECK(ce_actor_create(scene, &bad_actor_desc, &bad_actor) == CE_UNSUPPORTED);

            ce_actor_desc_default(&bad_actor_desc, sizeof bad_actor_desc);
            bad_actor_desc.name = "bad";
            bad_actor_desc.has_geometry = 1;
            bad_actor_desc.geometry.header.version = CE_STRUCT_VERSION + 1;
            CHECK(ce_actor_create(scene, &bad_actor_desc, &bad_actor) == CE_UNSUPPORTED);
        }

        ce_actor_desc ad;
        ce_actor_desc_default(&ad, sizeof ad);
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

        ce_actor actor = {0};
        ce_scene no_scene = {0};
        CHECK(ce_actor_create(no_scene, &ad, &actor) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_create(scene, NULL, &actor) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_create(scene, &ad, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_create(scene, &ad, &actor) == CE_OK);
        CHECK(actor.bits != 0);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);

        size_t count = 0;
        CHECK(ce_scene_actor_count(scene, &count) == CE_OK);
        CHECK(count == 1);
        ce_actor listed = {0};
        CHECK(ce_scene_actor_at(scene, 0, &listed) == CE_OK);
        CHECK(listed.bits == actor.bits);
        CHECK(ce_scene_actor_at(scene, 1, &listed) == CE_NOT_FOUND);

        ce_transform transform;
        CHECK(ce_actor_get_transform(scene, actor, &transform) == CE_OK);
        CHECK(transform.position.x == 1.0f && transform.position.y == 2.0f &&
              transform.position.z == 3.0f);
        CHECK(transform.rotation.yaw == 0.5f);
        CHECK(transform.scale.x == 2.0f);
        transform.position.x = 4.0f;
        transform.position.y = 5.0f;
        transform.position.z = 6.0f;
        CHECK(ce_actor_set_transform(scene, actor, &transform) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_actor_get_transform(scene, actor, &transform) == CE_OK);
        CHECK(transform.position.x == 4.0f && transform.position.y == 5.0f &&
              transform.position.z == 6.0f);

        char buffer[64];
        size_t size = 0;
        CHECK(ce_actor_name(scene, actor, NULL, &size) == CE_BUFFER_TOO_SMALL);
        CHECK(size == 5); /* "cube" + NUL */
        size = sizeof buffer;
        CHECK(ce_actor_name(scene, actor, buffer, &size) == CE_OK);
        CHECK(strcmp(buffer, "cube") == 0);
        char actor_exact[6];
        memset(actor_exact, 0x7F, sizeof actor_exact);
        size_t actor_exact_size = 5;
        CHECK(ce_actor_name(scene, actor, actor_exact, &actor_exact_size) == CE_OK);
        CHECK(actor_exact_size == 5);
        CHECK(memcmp(actor_exact, "cube", 5) == 0);
        CHECK(actor_exact[5] == 0x7F);
        CHECK(ce_actor_set_name(scene, actor, "crate") == CE_OK);
        size = sizeof buffer;
        CHECK(ce_actor_name(scene, actor, buffer, &size) == CE_OK);
        CHECK(strcmp(buffer, "crate") == 0);
        size = sizeof buffer;
        CHECK(ce_actor_guid(scene, actor, buffer, &size) == CE_OK);
        CHECK(strcmp(buffer, "guid-cube") == 0);
        size = sizeof buffer;
        CHECK(ce_actor_model_path(scene, actor, buffer, &size) == CE_OK);
        CHECK(strcmp(buffer, "") == 0);

        uint8_t visible = 0;
        CHECK(ce_actor_visible(scene, actor, &visible) == CE_OK);
        CHECK(visible == 1);
        CHECK(ce_actor_set_visible(scene, actor, 0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_actor_visible(scene, actor, &visible) == CE_OK);
        CHECK(visible == 0);

        ce_asset_state state = 0xFFFFFFFFu;
        CHECK(ce_actor_asset_state(scene, actor, &state) == CE_OK);
        CHECK(state == CE_ASSET_READY);

        CHECK(ce_actor_destroy(scene, actor) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_scene_actor_count(scene, &count) == CE_OK);
        CHECK(count == 0);
        CHECK(ce_actor_get_transform(scene, actor, &transform) == CE_NOT_FOUND);
        CHECK(ce_actor_destroy(scene, actor) == CE_NOT_FOUND);

        ce_geometry_desc geometry;
        ce_geometry_desc_default(&geometry, sizeof geometry);
        ce_model model = {0};
        {
            ce_geometry_desc bad_geometry;
            ce_geometry_desc_default(&bad_geometry, sizeof bad_geometry);
            bad_geometry.header.version = CE_STRUCT_VERSION + 1;
            CHECK(ce_model_import(scene, g_self_path, &bad_geometry, &model) ==
                  CE_UNSUPPORTED);
        }
        CHECK(ce_model_import(scene, NULL, &geometry, &model) == CE_INVALID_ARGUMENT);
        CHECK(ce_model_import(scene, "", &geometry, &model) == CE_INVALID_ARGUMENT);
        CHECK(ce_model_import(scene, "x.fbx", NULL, &model) == CE_INVALID_ARGUMENT);
        CHECK(ce_model_import(scene, "x.fbx", &geometry, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_model_state(scene, (ce_model){0}, &state) == CE_INVALID_ARGUMENT);
        CHECK(ce_model_release(scene, (ce_model){0}) == CE_INVALID_ARGUMENT);

        if (g_model_path != NULL) {
            geometry.model = g_model_path;
            CHECK(ce_model_import(scene, g_model_path, &geometry, &model) == CE_OK);
            CHECK(model.bits != 0);
            CHECK(ce_model_state(scene, model, &state) == CE_OK);
            CHECK(state <= CE_ASSET_FAILED);
            CHECK(ce_model_release(scene, model) == CE_OK);

            ce_actor_desc model_actor;
            ce_actor_desc_default(&model_actor, sizeof model_actor);
            model_actor.name = "modeled";
            model_actor.has_geometry = 1;
            model_actor.geometry = geometry;
            ce_actor model_handle = {0};
            CHECK(ce_actor_create(scene, &model_actor, &model_handle) == CE_OK);
            size = sizeof buffer;
            CHECK(ce_actor_model_path(scene, model_handle, buffer, &size) == CE_OK);
            CHECK(strcmp(buffer, g_model_path) == 0);
            CHECK(ce_actor_destroy(scene, model_handle) == CE_OK);
        }

        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "mechanics";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_actor_desc mech_desc;
        ce_actor_desc_default(&mech_desc, sizeof mech_desc);
        mech_desc.name = "mechanical";
        mech_desc.has_mechanics = 1;
        ce_actor mechanical = {0};
        CHECK(ce_actor_create(scene, &mech_desc, &mechanical) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        uint8_t has_body = 0;
        CHECK(ce_actor_has_body(scene, mechanical, &has_body) == CE_OK);
        CHECK(has_body == 1);

        ce_mechanics_state state;
        memset(&state, 0xA5, sizeof state);
        CHECK(ce_actor_get_mechanics(scene, mechanical, &state) == CE_OK);
        CHECK(state.body == CE_BODY_DYNAMIC);
        CHECK(state.mass == 1.0f);
        CHECK(state.restitution == 0.8f);
        CHECK(state.damping == 0.99f);

        ce_mechanics_state changed;
        ce_mechanics_state_default(&changed);
        changed.body = CE_BODY_STATIC;
        changed.mass = 5.0f;
        changed.restitution = 0.5f;
        CHECK(ce_actor_set_mechanics(scene, mechanical, &changed) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_actor_get_mechanics(scene, mechanical, &state) == CE_OK);
        CHECK(state.body == CE_BODY_STATIC);
        CHECK(state.mass == 5.0f);
        CHECK(state.restitution == 0.5f);
        changed.mass = 0.0f;
        CHECK(ce_actor_set_mechanics(scene, mechanical, &changed) == CE_INVALID_ARGUMENT);

        ce_mat4 matrix;
        CHECK(ce_actor_get_matrix(scene, mechanical, &matrix) == CE_OK);
        CHECK(nearf(matrix.m[0], 1.0f) && nearf(matrix.m[5], 1.0f));
        CHECK(nearf(matrix.m[10], 1.0f) && nearf(matrix.m[15], 1.0f));
        ce_mat4_identity(&matrix);
        matrix.m[12] = 4.0f;
        matrix.m[13] = 5.0f;
        matrix.m[14] = 6.0f;
        CHECK(ce_actor_set_matrix(scene, mechanical, &matrix) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_actor_get_matrix(scene, mechanical, &matrix) == CE_OK);
        CHECK(nearf(matrix.m[12], 4.0f) && nearf(matrix.m[13], 5.0f) &&
              nearf(matrix.m[14], 6.0f));
        CHECK(ce_actor_get_matrix(scene, mechanical, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_set_matrix(scene, mechanical, NULL) == CE_INVALID_ARGUMENT);

        ce_aabb bounds;
        CHECK(ce_actor_get_bounds(scene, mechanical, &bounds) == CE_OK);
        ce_move_state move_state;
        memset(&move_state, 0xA5, sizeof move_state);
        CHECK(ce_actor_get_move_state(scene, mechanical, &move_state) == CE_OK);
        CHECK(move_state.valid == 0);
        CHECK(move_state.status == CE_NOT_READY);
        ce_move_input move_input;
        ce_move_input_default(&move_input);
        move_input.dt = 0.0f;
        CHECK(ce_actor_move(scene, mechanical, &move_input) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_move(scene, mechanical, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_set_foot_plant(scene, mechanical, NULL, 3, 0.88f, 0.8f) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_actor_clear_foot_plant(scene, mechanical, NULL) == CE_INVALID_ARGUMENT);

        ce_actor_desc plain_desc;
        ce_actor_desc_default(&plain_desc, sizeof plain_desc);
        plain_desc.name = "plain";
        ce_actor plain = {0};
        CHECK(ce_actor_create(scene, &plain_desc, &plain) == CE_OK);
        CHECK(ce_actor_has_body(scene, plain, &has_body) == CE_OK);
        CHECK(has_body == 0);
        CHECK(ce_actor_set_mechanics(scene, plain, &changed) == CE_NOT_FOUND);

        ce_actor_desc old_desc;
        memset(&old_desc, 0xA5, sizeof old_desc);
        const size_t old_size = offsetof(ce_actor_desc, has_mechanics);
        ce_actor_desc_default(&old_desc, old_size);
        old_desc.name = "old-actor";
        old_desc.has_mechanics = 1; /* outside the declared old size: must be ignored */
        CHECK(old_desc.header.size == old_size);
        ce_actor old_actor = {0};
        CHECK(ce_actor_create(scene, &old_desc, &old_actor) == CE_OK);
        CHECK(ce_actor_has_body(scene, old_actor, &has_body) == CE_OK);
        CHECK(has_body == 0);

        CHECK(ce_actor_destroy(scene, mechanical) == CE_OK);
        CHECK(ce_actor_destroy(scene, plain) == CE_OK);
        CHECK(ce_actor_destroy(scene, old_actor) == CE_OK);
        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "environment";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);

        ce_environment_desc read_environment;
        ce_environment_desc_default(&read_environment, sizeof read_environment);
        CHECK(ce_scene_get_environment(scene, &read_environment) == CE_OK);
        CHECK(read_environment.sun_direction.y == 1.0f);
        CHECK(read_environment.sun_intensity == 200.0f);
        CHECK(read_environment.sky_intensity == 300.0f);
        CHECK(read_environment.gravity.y == -9.8f);
        CHECK(read_environment.floor_restitution == 0.6f);

        ce_environment_desc environment;
        ce_environment_desc_default(&environment, sizeof environment);
        environment.sun_direction.x = 0.5f;
        environment.sun_intensity = 12.5f;
        environment.sky_intensity = 34.5f;
        environment.gravity.y = -3.25f;
        environment.floor_y = 1.5f;
        environment.floor_restitution = 0.25f;
        environment.fixed_dt = 1.0f / 30.0f;
        CHECK(ce_scene_set_environment(scene, &environment) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        ce_environment_desc read_back;
        ce_environment_desc_default(&read_back, sizeof read_back);
        CHECK(ce_scene_get_environment(scene, &read_back) == CE_OK);
        CHECK(read_back.sun_direction.x == 0.5f);
        CHECK(read_back.sun_intensity == 12.5f);
        CHECK(read_back.sky_intensity == 34.5f);
        CHECK(read_back.gravity.y == -3.25f);
        CHECK(read_back.floor_y == 1.5f);
        CHECK(read_back.floor_restitution == 0.25f);
        CHECK(read_back.fixed_dt == 1.0f / 30.0f);

        CHECK(ce_scene_set_environment_with_lighting(scene, &environment, "") == CE_OK);
        CHECK(ce_scene_set_environment_with_lighting(scene, &environment, NULL) ==
              CE_INVALID_ARGUMENT);
        environment.header.version = CE_STRUCT_VERSION + 1;
        CHECK(ce_scene_set_environment(scene, &environment) == CE_UNSUPPORTED);
        CHECK(ce_scene_set_environment(scene, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_get_environment(scene, NULL) == CE_INVALID_ARGUMENT);

        ce_actor_desc actor_desc;
        ce_actor_desc_default(&actor_desc, sizeof actor_desc);
        actor_desc.name = "guid-actor";
        actor_desc.guid = "lookup-guid";
        ce_actor actor = {0};
        CHECK(ce_actor_create(scene, &actor_desc, &actor) == CE_OK);
        ce_actor found = {0};
        CHECK(ce_scene_actor_by_guid(scene, "lookup-guid", &found) == CE_OK);
        CHECK(found.bits == actor.bits);
        CHECK(ce_scene_actor_by_guid(scene, "missing-guid", &found) == CE_NOT_FOUND);
        CHECK(ce_scene_actor_by_guid(scene, NULL, &found) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_actor_by_guid(scene, "lookup-guid", NULL) == CE_INVALID_ARGUMENT);

        ce_camera_desc camera_desc;
        ce_camera_desc_default(&camera_desc, sizeof camera_desc);
        ce_camera camera1 = {0};
        ce_camera camera2 = {0};
        CHECK(ce_camera_create(scene, &camera_desc, &camera1) == CE_OK);
        CHECK(ce_camera_create(scene, &camera_desc, &camera2) == CE_OK);
        size_t camera_count = 0;
        CHECK(ce_scene_camera_count(scene, &camera_count) == CE_OK);
        CHECK(camera_count == 2);
        ce_camera listed = {0};
        CHECK(ce_scene_camera_at(scene, 0, &listed) == CE_OK);
        CHECK(listed.bits == camera1.bits);
        CHECK(ce_scene_camera_at(scene, 1, &listed) == CE_OK);
        CHECK(listed.bits == camera2.bits);
        CHECK(ce_scene_camera_at(scene, 2, &listed) == CE_NOT_FOUND);
        ce_camera active = {0};
        CHECK(ce_scene_active_camera(scene, &active) == CE_OK);
        CHECK(active.bits == camera1.bits);
        CHECK(ce_scene_set_active_camera(scene, camera2) == CE_OK);
        CHECK(ce_scene_active_camera(scene, &active) == CE_OK);
        CHECK(active.bits == camera2.bits);
        CHECK(ce_scene_active_camera(scene, NULL) == CE_INVALID_ARGUMENT);

        CHECK(ce_camera_destroy(scene, camera1) == CE_OK);
        CHECK(ce_camera_destroy(scene, camera2) == CE_OK);
        CHECK(ce_actor_destroy(scene, actor) == CE_OK);
        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "audio";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_sound_desc desc;
        ce_sound_desc_default(&desc, sizeof desc);
        ce_sound sound = {0};
        CHECK(ce_scene_play_sound(scene, NULL, &sound) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_play_sound(scene, &desc, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_play_sound(scene, &desc, &sound) == CE_INVALID_ARGUMENT);
        desc.header.version = CE_STRUCT_VERSION + 1;
        CHECK(ce_scene_play_sound(scene, &desc, &sound) == CE_UNSUPPORTED);
        desc.header.version = CE_STRUCT_VERSION;
        desc.path = "ghost.ogg";
        desc.source = (ce_actor){0xDEADBEEF12345678ull};
        CHECK(ce_scene_play_sound(scene, &desc, &sound) == CE_NOT_FOUND);
        uint32_t count = 99;
        CHECK(ce_scene_sound_count(scene, &count) == CE_OK);
        CHECK(count == 0);
        CHECK(ce_scene_stop_sound(scene, (ce_sound){0}) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_stop_sound(scene, (ce_sound){0xDEADBEEF12345678ull}) == CE_NOT_FOUND);
        CHECK(ce_scene_sound_count(scene, NULL) == CE_INVALID_ARGUMENT);

        const char* wav_path = "c_api_audio_smoke.wav";
        CHECK(write_test_wav(wav_path));
        ce_scene_desc other_desc;
        ce_scene_desc_default(&other_desc, sizeof other_desc);
        other_desc.name = "audio-other";
        ce_scene other_scene = {0};
        CHECK(ce_scene_create(&other_desc, &other_scene) == CE_OK);
        desc.path = wav_path;
        desc.source = (ce_actor){0};
        desc.loop = 0;
        desc.volume = 0.5f;
        CHECK(ce_scene_play_sound(scene, &desc, &sound) == CE_OK);
        CHECK(sound.bits != 0);
        count = 0;
        CHECK(ce_scene_sound_count(scene, &count) == CE_OK);
        CHECK(count == 1);
        CHECK(ce_scene_stop_sound(other_scene, sound) == CE_NOT_FOUND);
        CHECK(ce_scene_stop_sound(scene, sound) == CE_OK);
        CHECK(ce_scene_sound_count(scene, &count) == CE_OK);
        CHECK(count == 0);
        CHECK(ce_scene_stop_sound(scene, sound) == CE_NOT_FOUND);
        CHECK(ce_scene_destroy(other_scene) == CE_OK);
        remove(wav_path);
        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "screenshots";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_screenshot_desc desc;
        ce_screenshot_desc_default(&desc, sizeof desc);
        ce_screenshot shot = {0};
        CHECK(ce_scene_request_screenshot(scene, NULL, &shot) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_request_screenshot(scene, &desc, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_request_screenshot(scene, &desc, &shot) == CE_INVALID_ARGUMENT);
        desc.header.version = CE_STRUCT_VERSION + 1;
        CHECK(ce_scene_request_screenshot(scene, &desc, &shot) == CE_UNSUPPORTED);
        desc.header.version = CE_STRUCT_VERSION;
        desc.path = "ghost.png";
        desc.camera = (ce_camera){0xDEADBEEF12345678ull};
        CHECK(ce_scene_request_screenshot(scene, &desc, &shot) == CE_NOT_FOUND);

        ce_screenshot_state state;
        CHECK(ce_scene_screenshot_state(scene, (ce_screenshot){0}, &state) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_scene_screenshot_state(scene, (ce_screenshot){0xDEADBEEF12345678ull},
                                        &state) == CE_NOT_FOUND);
        CHECK(ce_scene_screenshot_state(scene, (ce_screenshot){0}, NULL) ==
              CE_INVALID_ARGUMENT);
        char path[64];
        size_t path_size = sizeof path;
        CHECK(ce_scene_screenshot_path(scene, (ce_screenshot){0}, path, &path_size) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_scene_screenshot_path(scene, (ce_screenshot){0xDEADBEEF12345678ull},
                                       path, &path_size) == CE_NOT_FOUND);
        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "animation";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_actor_desc actor_desc;
        ce_actor_desc_default(&actor_desc, sizeof actor_desc);
        actor_desc.name = "animated";
        actor_desc.guid = "animated";
        ce_actor actor = {0};
        CHECK(ce_actor_create(scene, &actor_desc, &actor) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);

        ce_animation_state state;
        CHECK(ce_actor_animation_state(scene, actor, &state) == CE_OK);
        CHECK(state.clip_count == 0);
        CHECK(state.time_seconds == 0.0);
        CHECK(state.transition_weight == 0.0f);
        CHECK(state.speed_scale == 1.0);
        CHECK(state.paused == 0);
        CHECK(state.loop == 1);
        CHECK(state.finished == 0);
        CHECK(ce_actor_animation_state(scene, actor, NULL) == CE_INVALID_ARGUMENT);

        uint32_t clip_count = 99;
        CHECK(ce_actor_animation_clip_count(scene, actor, &clip_count) == CE_OK);
        CHECK(clip_count == 0);
        ce_animation_clip_info clip_info;
        CHECK(ce_actor_animation_clip_info(scene, actor, 0, &clip_info) == CE_NOT_FOUND);
        CHECK(ce_actor_animation_clip_count(scene, actor, NULL) == CE_INVALID_ARGUMENT);

        char text[64];
        size_t text_size = 0;
        CHECK(ce_actor_animation_current_clip(scene, actor, NULL, &text_size) ==
              CE_BUFFER_TOO_SMALL);
        CHECK(text_size == 1);
        text_size = sizeof text;
        CHECK(ce_actor_animation_current_clip(scene, actor, text, &text_size) == CE_OK);
        CHECK(strcmp(text, "") == 0);
        CHECK(ce_actor_animation_current_clip(scene, actor, text, NULL) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_actor_animation_target_clip(scene, actor, text, &text_size) == CE_OK);
        CHECK(strcmp(text, "") == 0);
        text_size = 0;
        CHECK(ce_actor_animation_load_status(scene, actor, NULL, &text_size) ==
              CE_BUFFER_TOO_SMALL);
        CHECK(text_size > 1);
        text_size = sizeof text;
        CHECK(ce_actor_animation_load_status(scene, actor, text, &text_size) == CE_OK);
        CHECK(text_size > 1 && text[0] != '\0');
        CHECK(ce_actor_animation_load_error(scene, actor, text, &text_size) == CE_OK);
        CHECK(strcmp(text, "") == 0);
        CHECK(ce_actor_animation_clip_id(scene, actor, 0, text, &text_size) ==
              CE_NOT_FOUND);
        CHECK(ce_actor_animation_clip_name(scene, actor, 0, text, &text_size) ==
              CE_NOT_FOUND);

        CHECK(ce_actor_play_animation(scene, actor, NULL, 0.2f) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_play_animation(scene, actor, "", 0.2f) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_play_animation(scene, actor, "walk", -0.1f) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_actor_play_animation(scene, actor, "walk", 0.2f) == CE_NOT_READY);
        CHECK(ce_actor_pause_animation(scene, actor, 1) == CE_NOT_READY);
        CHECK(ce_actor_set_animation_speed(scene, actor, -1.0f) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_animation_load_status(scene, actor, NULL, NULL) ==
              CE_INVALID_ARGUMENT);

        CHECK(ce_actor_destroy(scene, actor) == CE_OK);
        CHECK(ce_actor_animation_state(scene, actor, &state) == CE_NOT_FOUND);
        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "triggers";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_actor_desc target_desc;
        ce_actor_desc_default(&target_desc, sizeof target_desc);
        target_desc.name = "trigger-target";
        target_desc.guid = "trigger-target";
        ce_actor target = {0};
        CHECK(ce_actor_create(scene, &target_desc, &target) == CE_OK);
        ce_actor_desc observer_desc;
        ce_actor_desc_default(&observer_desc, sizeof observer_desc);
        observer_desc.name = "trigger-observer";
        observer_desc.guid = "trigger-observer";
        ce_actor observer = {0};
        CHECK(ce_actor_create(scene, &observer_desc, &observer) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);

        ce_trigger trigger = {0};
        ce_trigger invalid_trigger = {0};
        CHECK(ce_scene_create_trigger(scene, target, 5.0f, "zone", &trigger) == CE_OK);
        CHECK(trigger.bits != 0);
        CHECK(ce_scene_create_trigger(scene, target, 5.0f, "zone", NULL) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_scene_create_trigger(scene, target, 5.0f, NULL, &invalid_trigger) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_scene_create_trigger(scene, target, -1.0f, "zone", &invalid_trigger) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_scene_create_trigger(scene, (ce_actor){0xDEADBEEF12345678ull}, 5.0f, "zone",
                                      &invalid_trigger) == CE_NOT_FOUND);

        ce_trigger_events events = {0};
        CHECK(ce_scene_poll_triggers(scene, observer, &events) == CE_OK);
        CHECK(events.bits != 0);
        size_t event_count = 0;
        CHECK(ce_trigger_events_count(events, &event_count) == CE_OK);
        CHECK(event_count == 1);
        CHECK(ce_trigger_events_count(events, NULL) == CE_INVALID_ARGUMENT);

        ce_trigger_event event;
        CHECK(ce_trigger_events_get(events, 0, &event) == CE_OK);
        CHECK(event.entered == 1);
        CHECK(event.id != 0);
        CHECK(ce_trigger_events_get(events, 1, &event) == CE_NOT_FOUND);
        CHECK(ce_trigger_events_get(events, 0, NULL) == CE_INVALID_ARGUMENT);

        char trigger_name[64];
        size_t trigger_name_size = 0;
        CHECK(ce_trigger_events_name(events, 0, NULL, &trigger_name_size) ==
              CE_BUFFER_TOO_SMALL);
        CHECK(trigger_name_size == 5);
        trigger_name_size = sizeof trigger_name;
        CHECK(ce_trigger_events_name(events, 0, trigger_name, &trigger_name_size) == CE_OK);
        CHECK(strcmp(trigger_name, "zone") == 0);
        CHECK(ce_trigger_events_name(events, 1, trigger_name, &trigger_name_size) ==
              CE_NOT_FOUND);
        char target_guid[64];
        size_t target_guid_size = sizeof target_guid;
        CHECK(ce_trigger_events_target(events, 0, target_guid, &target_guid_size) == CE_OK);
        CHECK(strcmp(target_guid, "trigger-target") == 0);
        CHECK(ce_trigger_events_target(events, 1, target_guid, &target_guid_size) ==
              CE_NOT_FOUND);
        CHECK(ce_trigger_events_release(events) == CE_OK);
        CHECK(ce_trigger_events_release(events) == CE_NOT_FOUND);
        CHECK(ce_trigger_events_release((ce_trigger_events){0}) == CE_INVALID_ARGUMENT);
        CHECK(ce_trigger_events_count(events, &event_count) == CE_NOT_FOUND);

        CHECK(ce_scene_poll_triggers(scene, observer, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_scene_poll_triggers(scene, (ce_actor){0xDEADBEEF12345678ull}, &events) ==
              CE_NOT_FOUND);
        CHECK(ce_scene_poll_triggers(scene, observer, &events) == CE_OK);
        CHECK(events.bits != 0);
        CHECK(ce_trigger_events_count(events, &event_count) == CE_OK);
        CHECK(event_count == 0);
        CHECK(ce_trigger_events_release(events) == CE_OK);

        CHECK(ce_scene_destroy_trigger(scene, trigger) == CE_OK);
        CHECK(ce_scene_destroy_trigger(scene, trigger) == CE_NOT_FOUND);
        CHECK(ce_scene_destroy_trigger(scene, (ce_trigger){0}) == CE_INVALID_ARGUMENT);
        CHECK(ce_actor_destroy(scene, target) == CE_OK);
        CHECK(ce_actor_destroy(scene, observer) == CE_OK);
        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "trigger-snapshot";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_actor_desc target_desc;
        ce_actor_desc_default(&target_desc, sizeof target_desc);
        target_desc.name = "snapshot-target";
        target_desc.guid = "snapshot-target";
        ce_actor target = {0};
        CHECK(ce_actor_create(scene, &target_desc, &target) == CE_OK);
        ce_actor_desc observer_desc;
        ce_actor_desc_default(&observer_desc, sizeof observer_desc);
        observer_desc.name = "snapshot-observer";
        ce_actor observer = {0};
        CHECK(ce_actor_create(scene, &observer_desc, &observer) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);

        ce_trigger trigger = {0};
        CHECK(ce_scene_create_trigger(scene, target, 5.0f, "snapshot-zone", &trigger) ==
              CE_OK);
        ce_trigger_events events = {0};
        CHECK(ce_scene_poll_triggers(scene, observer, &events) == CE_OK);
        size_t event_count = 0;
        CHECK(ce_trigger_events_count(events, &event_count) == CE_OK);
        CHECK(event_count == 1);

        CHECK(ce_actor_destroy(scene, target) == CE_OK);
        CHECK(ce_actor_destroy(scene, observer) == CE_OK);
        CHECK(ce_scene_destroy(scene) == CE_OK);

        CHECK(ce_trigger_events_count(events, &event_count) == CE_OK);
        CHECK(event_count == 1);
        ce_trigger_event event;
        CHECK(ce_trigger_events_get(events, 0, &event) == CE_OK);
        CHECK(event.entered == 1);
        char name[32];
        size_t name_size = sizeof name;
        CHECK(ce_trigger_events_name(events, 0, name, &name_size) == CE_OK);
        CHECK(strcmp(name, "snapshot-zone") == 0);
        char target_guid[32];
        size_t target_guid_size = sizeof target_guid;
        CHECK(ce_trigger_events_target(events, 0, target_guid, &target_guid_size) == CE_OK);
        CHECK(strcmp(target_guid, "snapshot-target") == 0);
        CHECK(ce_trigger_events_release(events) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "materials";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_material_override override_row;
        ce_material_override_default(&override_row);
        override_row.name = "Body";
        override_row.has_metallic = 1;
        override_row.metallic = 0.75f;
        override_row.has_roughness = 1;
        override_row.roughness = 0.25f;

        ce_actor_desc actor_desc;
        ce_actor_desc_default(&actor_desc, sizeof actor_desc);
        actor_desc.name = "material-actor";
        actor_desc.has_appearance = 1;
        actor_desc.appearance.base_color.has_constant = 1;
        actor_desc.appearance.base_color.constant = (ce_vec3){0.1f, 0.2f, 0.3f};
        actor_desc.materials = &override_row;
        actor_desc.material_count = 1;
        ce_actor actor = {0};
        CHECK(ce_actor_create(scene, &actor_desc, &actor) == CE_OK);

        uint32_t material_count = 0;
        CHECK(ce_actor_material_count(scene, actor, &material_count) == CE_OK);
        CHECK(material_count == 1);
        CHECK(ce_actor_material_count(scene, actor, NULL) == CE_INVALID_ARGUMENT);

        char material_name[32];
        size_t material_name_size = 0;
        CHECK(ce_actor_material_name(scene, actor, 0, NULL, &material_name_size) ==
              CE_BUFFER_TOO_SMALL);
        CHECK(material_name_size == 5);
        material_name_size = sizeof material_name;
        CHECK(ce_actor_material_name(scene, actor, 0, material_name,
                                     &material_name_size) == CE_OK);
        CHECK(strcmp(material_name, "Body") == 0);
        CHECK(ce_actor_material_name(scene, actor, 1, material_name,
                                     &material_name_size) == CE_NOT_FOUND);

        ce_material_state material_state;
        CHECK(ce_actor_material_get(scene, actor, 0, &material_state) == CE_OK);
        CHECK(nearf(material_state.metallic, 0.75f));
        CHECK(nearf(material_state.roughness, 0.25f));
        CHECK(ce_actor_material_get(scene, actor, 1, &material_state) == CE_NOT_FOUND);
        CHECK(ce_actor_material_get(scene, actor, 0, NULL) == CE_INVALID_ARGUMENT);

        ce_material_override observed;
        memset(&observed, 0xA5, sizeof observed);
        CHECK(ce_actor_material_override_get(scene, actor, 0, &observed) == CE_OK);
        CHECK(observed.name == NULL);
        CHECK(observed.has_metallic == 1);
        CHECK(nearf(observed.metallic, 0.75f));
        CHECK(observed.has_roughness == 1);
        CHECK(nearf(observed.roughness, 0.25f));
        CHECK(ce_actor_material_override_get(scene, actor, 1, &observed) ==
              CE_NOT_FOUND);
        material_name_size = sizeof material_name;
        CHECK(ce_actor_material_override_name(scene, actor, 0, material_name,
                                              &material_name_size) == CE_OK);
        CHECK(strcmp(material_name, "Body") == 0);
        CHECK(ce_actor_material_override_name(scene, actor, 1, material_name,
                                              &material_name_size) == CE_NOT_FOUND);

        ce_material_override replacement;
        ce_material_override_default(&replacement);
        replacement.name = "New";
        replacement.has_base_color = 1;
        replacement.base_color = (ce_color4){1.0f, 0.0f, 0.0f, 1.0f};
        replacement.has_unlit = 1;
        replacement.unlit = 1;
        CHECK(ce_actor_set_material_overrides(scene, actor, &replacement, 1) == CE_OK);
        CHECK(ce_actor_material_count(scene, actor, &material_count) == CE_OK);
        CHECK(material_count == 1);
        CHECK(ce_actor_material_get(scene, actor, 0, &material_state) == CE_OK);
        CHECK(nearf(material_state.base_color.r, 1.0f));
        CHECK(nearf(material_state.base_color.g, 0.0f));
        CHECK(material_state.unlit == 1);
        material_name_size = sizeof material_name;
        CHECK(ce_actor_material_override_name(scene, actor, 0, material_name,
                                              &material_name_size) == CE_OK);
        CHECK(strcmp(material_name, "New") == 0);

        ce_material_override invalid_row;
        ce_material_override_default(&invalid_row);
        invalid_row.name = NULL;
        CHECK(ce_actor_set_material_overrides(scene, actor, &invalid_row, 1) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_actor_set_material_overrides(scene, actor, NULL, 1) ==
              CE_INVALID_ARGUMENT);
        CHECK(ce_actor_set_material_overrides(scene, actor, NULL, 0) == CE_OK);
        CHECK(ce_actor_material_count(scene, actor, &material_count) == CE_OK);
        CHECK(material_count == 0);

        ce_actor_desc invalid_material_desc;
        ce_actor_desc_default(&invalid_material_desc, sizeof invalid_material_desc);
        invalid_material_desc.name = "invalid-material";
        invalid_material_desc.materials = &invalid_row;
        invalid_material_desc.material_count = 1;
        ce_actor invalid_actor = {0};
        CHECK(ce_actor_create(scene, &invalid_material_desc, &invalid_actor) ==
              CE_INVALID_ARGUMENT);

        ce_actor_desc invalid_appearance_desc;
        ce_actor_desc_default(&invalid_appearance_desc, sizeof invalid_appearance_desc);
        invalid_appearance_desc.name = "invalid-appearance";
        invalid_appearance_desc.has_appearance = 1;
        invalid_appearance_desc.appearance.material = NULL;
        CHECK(ce_actor_create(scene, &invalid_appearance_desc, &invalid_actor) ==
              CE_INVALID_ARGUMENT);

        ce_actor_desc invalid_texture_desc;
        ce_actor_desc_default(&invalid_texture_desc, sizeof invalid_texture_desc);
        invalid_texture_desc.name = "invalid-texture";
        invalid_texture_desc.has_appearance = 1;
        invalid_texture_desc.appearance.has_normal = 1;
        invalid_texture_desc.appearance.normal.path = NULL;
        CHECK(ce_actor_create(scene, &invalid_texture_desc, &invalid_actor) ==
              CE_INVALID_ARGUMENT);

        const size_t pre_material_size = offsetof(ce_actor_desc, materials);
        ce_actor_desc legacy_desc;
        memset(&legacy_desc, 0xA5, sizeof legacy_desc);
        ce_actor_desc_default(&legacy_desc, pre_material_size);
        legacy_desc.name = "legacy-material-actor";
        legacy_desc.materials = (const ce_material_override*)1;
        legacy_desc.material_count = 3;
        legacy_desc.has_appearance = 1;
        legacy_desc.appearance.material = NULL;
        ce_actor legacy_actor = {0};
        CHECK(ce_actor_create(scene, &legacy_desc, &legacy_actor) == CE_OK);
        CHECK(ce_actor_material_count(scene, legacy_actor, &material_count) == CE_OK);
        CHECK(material_count == 0);

        CHECK(ce_actor_destroy(scene, actor) == CE_OK);
        CHECK(ce_actor_destroy(scene, legacy_actor) == CE_OK);
        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "cameras";
        ce_scene scene = {0};
        CHECK(ce_scene_create(&sd, &scene) == CE_OK);

        ce_camera_desc cd;
        ce_camera_desc_default(&cd, sizeof cd);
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
            ce_camera_desc bad_camera_desc;
            ce_camera_desc_default(&bad_camera_desc, sizeof bad_camera_desc);
            bad_camera_desc.header.version = 0;
            ce_camera bad_camera = {0};
            CHECK(ce_camera_create(scene, &bad_camera_desc, &bad_camera) ==
                  CE_INVALID_ARGUMENT);
        }

        ce_camera camera = {0};
        CHECK(ce_camera_create(scene, NULL, &camera) == CE_INVALID_ARGUMENT);
        CHECK(ce_camera_create(scene, &cd, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_camera_create(scene, &cd, &camera) == CE_OK);
        CHECK(camera.bits != 0);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);

        ce_pose pose;
        CHECK(ce_camera_get_pose(scene, camera, &pose) == CE_OK);
        CHECK(pose.position.x == 10.0f && pose.position.y == 20.0f &&
              pose.position.z == 30.0f);
        CHECK(pose.forward.z == -1.0f);
        CHECK(pose.fov == 60.0f);
        pose.position.x = -1.0f;
        CHECK(ce_camera_set_pose(scene, camera, &pose) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_camera_get_pose(scene, camera, &pose) == CE_OK);
        CHECK(pose.position.x == -1.0f);

        ce_view view;
        CHECK(ce_camera_get_view(scene, camera, &view) == CE_OK);
        CHECK(view.open == 1);
        CHECK(view.width == 1280 && view.height == 720);
        view.open = 0;
        view.width = 800;
        view.height = 600;
        CHECK(ce_camera_set_view(scene, camera, &view) == CE_OK);
        CHECK(ce_camera_get_view(scene, camera, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_camera_set_view(scene, camera, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_camera_get_view(scene, camera, &view) == CE_OK);
        CHECK(view.open == 0);
        CHECK(view.width == 800 && view.height == 600);

        ce_projection projection;
        CHECK(ce_camera_get_projection(scene, camera, &projection) == CE_OK);
        CHECK(projection.near_plane == 0.05f);
        CHECK(projection.far_plane == 500.0f);
        CHECK(projection.mirrored == 0);
        projection.mirrored = 1;
        projection.near_plane = 0.2f;
        CHECK(ce_camera_set_projection(scene, camera, &projection) == CE_OK);
        CHECK(ce_camera_get_projection(scene, camera, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_camera_set_projection(scene, camera, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_camera_get_projection(scene, camera, &projection) == CE_OK);
        CHECK(projection.mirrored == 1);
        CHECK(projection.near_plane == 0.2f);

        char vision_buffer[64];
        size_t vision_size = 0;
        CHECK(ce_camera_vision_render_mode(scene, camera, NULL, &vision_size) ==
              CE_BUFFER_TOO_SMALL);
        CHECK(vision_size == 13);
        vision_size = sizeof vision_buffer;
        CHECK(ce_camera_vision_render_mode(scene, camera, vision_buffer, &vision_size) ==
              CE_OK);
        CHECK(strcmp(vision_buffer, "path_tracing") == 0);
        vision_size = sizeof vision_buffer;
        CHECK(ce_camera_vision_denoiser(scene, camera, vision_buffer, &vision_size) ==
              CE_OK);
        CHECK(vision_size > 1);
        uint8_t denoise = 0xFF;
        CHECK(ce_camera_vision_denoise(scene, camera, &denoise) == CE_OK);

        ce_vision_settings vision;
        ce_vision_settings_default(&vision);
        vision.render_mode = "restir";
        vision.denoiser = "reblur";
        vision.denoise = 1;
        CHECK(ce_camera_set_vision(scene, camera, &vision) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        vision_size = sizeof vision_buffer;
        CHECK(ce_camera_vision_render_mode(scene, camera, vision_buffer, &vision_size) ==
              CE_OK);
        CHECK(strcmp(vision_buffer, "restir") == 0);
        vision_size = sizeof vision_buffer;
        CHECK(ce_camera_vision_denoiser(scene, camera, vision_buffer, &vision_size) ==
              CE_OK);
        CHECK(strcmp(vision_buffer, "reblur") == 0);
        CHECK(ce_camera_vision_denoise(scene, camera, &denoise) == CE_OK);
        CHECK(denoise == 1);
        CHECK(ce_camera_set_vision_with_overrides(scene, camera, &vision, "", "") == CE_OK);
        CHECK(ce_camera_set_vision(scene, camera, NULL) == CE_INVALID_ARGUMENT);
        CHECK(ce_camera_vision_denoise(scene, camera, NULL) == CE_INVALID_ARGUMENT);

        CHECK(ce_scene_set_active_camera(scene, camera) == CE_OK);
        CHECK(ce_scene_set_active_camera(scene, (ce_camera){0}) == CE_INVALID_ARGUMENT);

        CHECK(ce_camera_destroy(scene, camera) == CE_OK);
        CHECK(ce_tick(0.0) == CE_OK);
        CHECK(ce_camera_get_pose(scene, camera, &pose) == CE_NOT_FOUND);
        CHECK(ce_scene_set_active_camera(scene, camera) == CE_NOT_FOUND);

        CHECK(ce_scene_destroy(scene) == CE_OK);
    }

    {
        ce_scene_desc sd;
        ce_scene_desc_default(&sd, sizeof sd);
        sd.name = "scope-a";
        ce_scene scope_a = {0};
        CHECK(ce_scene_create(&sd, &scope_a) == CE_OK);
        sd.name = "scope-b";
        ce_scene scope_b = {0};
        CHECK(ce_scene_create(&sd, &scope_b) == CE_OK);

        ce_actor_desc ad;
        ce_actor_desc_default(&ad, sizeof ad);
        ad.name = "actor-a";
        ce_actor actor_a = {0};
        CHECK(ce_actor_create(scope_a, &ad, &actor_a) == CE_OK);
        ad.name = "actor-b";
        ce_actor actor_b = {0};
        CHECK(ce_actor_create(scope_b, &ad, &actor_b) == CE_OK);
        CHECK(actor_a.bits != actor_b.bits);
        ce_transform transform;
        CHECK(ce_actor_get_transform(scope_b, actor_a, &transform) == CE_NOT_FOUND);
        CHECK(ce_actor_get_transform(scope_a, actor_b, &transform) == CE_NOT_FOUND);

        ce_camera_desc cd;
        ce_camera_desc_default(&cd, sizeof cd);
        ce_camera camera_a = {0};
        ce_camera camera_b = {0};
        CHECK(ce_camera_create(scope_a, &cd, &camera_a) == CE_OK);
        CHECK(ce_camera_create(scope_b, &cd, &camera_b) == CE_OK);
        CHECK(camera_a.bits != camera_b.bits);
        ce_pose pose;
        CHECK(ce_camera_get_pose(scope_b, camera_a, &pose) == CE_NOT_FOUND);
        CHECK(ce_camera_get_pose(scope_a, camera_b, &pose) == CE_NOT_FOUND);
        CHECK(ce_scene_set_active_camera(scope_a, camera_b) == CE_NOT_FOUND);

        ce_trigger scope_trigger = {0};
        CHECK(ce_scene_create_trigger(scope_a, actor_a, 5.0f, "scope-zone", &scope_trigger) ==
              CE_OK);
        CHECK(ce_scene_destroy_trigger(scope_b, scope_trigger) == CE_NOT_FOUND);
        CHECK(ce_scene_destroy_trigger(scope_a, scope_trigger) == CE_OK);

        ce_geometry_desc geometry;
        ce_geometry_desc_default(&geometry, sizeof geometry);
        ce_model garbage = {0xDEADBEEF12345678ull};
        ce_asset_state state = 0;
        CHECK(ce_model_state(scope_a, garbage, &state) == CE_NOT_FOUND);
        {
            ce_actor_desc bad_geometry_actor;
            ce_actor_desc_default(&bad_geometry_actor, sizeof bad_geometry_actor);
            bad_geometry_actor.name = "bad-geometry";
            bad_geometry_actor.has_geometry = 1;
            bad_geometry_actor.geometry.model_handle = garbage;
            ce_actor bad_actor = {0};
            CHECK(ce_actor_create(scope_a, &bad_geometry_actor, &bad_actor) == CE_NOT_FOUND);
        }
        if (g_model_path != NULL) {
            ce_model model_a = {0};
            ce_model model_b = {0};
            CHECK(ce_model_import(scope_a, g_model_path, &geometry, &model_a) == CE_OK);
            CHECK(ce_model_import(scope_b, g_model_path, &geometry, &model_b) == CE_OK);
            CHECK(model_a.bits != model_b.bits);
            CHECK(ce_model_state(scope_b, model_a, &state) == CE_NOT_FOUND);
            CHECK(ce_model_state(scope_a, model_b, &state) == CE_NOT_FOUND);
            ce_geometry_desc reused_geometry = geometry;
            reused_geometry.model_handle = model_a;
            ce_actor_desc reuse_desc;
            ce_actor_desc_default(&reuse_desc, sizeof reuse_desc);
            reuse_desc.name = "reused-model-actor";
            reuse_desc.guid = "reused-model-actor";
            reuse_desc.has_geometry = 1;
            reuse_desc.geometry = reused_geometry;
            ce_actor reused_actor = {0};
            CHECK(ce_actor_create(scope_a, &reuse_desc, &reused_actor) == CE_OK);
            CHECK(ce_actor_destroy(scope_a, reused_actor) == CE_OK);
            CHECK(ce_model_release(scope_a, model_a) == CE_OK);
            CHECK(ce_model_state(scope_a, model_a, &state) == CE_NOT_FOUND);
            CHECK(ce_model_state(scope_b, model_b, &state) == CE_OK);
        }

        CHECK(ce_actor_destroy(scope_a, actor_a) == CE_OK);
        CHECK(ce_actor_destroy(scope_b, actor_b) == CE_OK);
        CHECK(ce_camera_destroy(scope_a, camera_a) == CE_OK);
        CHECK(ce_camera_destroy(scope_b, camera_b) == CE_OK);
        CHECK(ce_scene_destroy(scope_a) == CE_OK);
        CHECK(ce_scene_destroy(scope_b) == CE_OK);
    }

    ce_scene_desc live_desc;
    ce_scene_desc_default(&live_desc, sizeof live_desc);
    live_desc.name = "live-until-shutdown";
    ce_scene live_scene = {0};
    CHECK(ce_scene_create(&live_desc, &live_scene) == CE_OK);

    ce_actor_desc live_target_desc;
    ce_actor_desc_default(&live_target_desc, sizeof live_target_desc);
    live_target_desc.name = "live-trigger-target";
    live_target_desc.guid = "live-trigger-target";
    ce_actor live_target = {0};
    CHECK(ce_actor_create(live_scene, &live_target_desc, &live_target) == CE_OK);
    ce_actor_desc live_observer_desc;
    ce_actor_desc_default(&live_observer_desc, sizeof live_observer_desc);
    live_observer_desc.name = "live-trigger-observer";
    ce_actor live_observer = {0};
    CHECK(ce_actor_create(live_scene, &live_observer_desc, &live_observer) == CE_OK);
    CHECK(ce_tick(0.0) == CE_OK);
    CHECK(ce_tick(0.0) == CE_OK);
    CHECK(ce_tick(0.0) == CE_OK);
    CHECK(ce_tick(0.0) == CE_OK);
    ce_trigger live_trigger = {0};
    CHECK(ce_scene_create_trigger(live_scene, live_target, 5.0f, "live-zone",
                                  &live_trigger) == CE_OK);
    ce_trigger_events live_events = {0};
    CHECK(ce_scene_poll_triggers(live_scene, live_observer, &live_events) == CE_OK);
    size_t live_event_count = 0;
    CHECK(ce_trigger_events_count(live_events, &live_event_count) == CE_OK);
    CHECK(live_event_count == 1);

    ce_request_exit();
    CHECK(ce_should_exit() == 1);
    CHECK(ce_shutdown() == CE_OK);
    CHECK(ce_initialized() == 0);
    CHECK(ce_should_exit() == 1);
    {
        size_t remaining = 99;
        CHECK(ce_engine_scene_count(&remaining) == CE_OK);
        CHECK(remaining == 0);
        char shutdown_name[16];
        size_t shutdown_size = sizeof shutdown_name;
        CHECK(ce_scene_name(live_scene, shutdown_name, &shutdown_size) == CE_NOT_FOUND);
        size_t shutdown_events = 99;
        CHECK(ce_trigger_events_count(live_events, &shutdown_events) == CE_NOT_FOUND);
        CHECK(ce_trigger_events_release(live_events) == CE_NOT_FOUND);
    }
    CHECK(ce_flush() == CE_SHUTTING_DOWN);
    CHECK(ce_initialize(&desc) == CE_UNSUPPORTED);

    if (failures != 0) {
        fprintf(stderr, "SdkCApiTests: %d failure(s)\n", failures);
        return 1;
    }
    printf("SdkCApiTests: all checks passed\n");
    return 0;
}
