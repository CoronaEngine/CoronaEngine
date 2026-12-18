#include "ce_internal.h"

#include <cstddef>
#include <span>
#include <utility>
#include <vector>

using namespace Corona::Sdk;

namespace {

ce_transform to_ce_transform(const Transform& value) {
    return ce_transform{
        ce_vec3{value.position.x, value.position.y, value.position.z},
        ce_euler_radians{value.rotation.pitch, value.rotation.yaw, value.rotation.roll},
        ce_vec3{value.scale.x, value.scale.y, value.scale.z},
    };
}

Transform to_cpp_transform(const ce_transform& value) {
    Transform transform{};
    transform.position = ktm::fvec3{value.position.x, value.position.y, value.position.z};
    transform.rotation = EulerRadians{value.rotation.pitch, value.rotation.yaw,
                                      value.rotation.roll};
    transform.scale = ktm::fvec3{value.scale.x, value.scale.y, value.scale.z};
    return transform;
}

ktm::fmat4x4 to_cpp_matrix(const ce_mat4& value) {
    ktm::fmat4x4 matrix = ktm::fmat4x4::from_eye();
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            matrix[column][row] = value.m[column * 4 + row];
        }
    }
    return matrix;
}

ce_mat4 to_ce_matrix(const ktm::fmat4x4& matrix) {
    ce_mat4 result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            result.m[column * 4 + row] = matrix[column][row];
        }
    }
    return result;
}

bool valid_body_type(ce_body_type body) {
    return body <= CE_BODY_KINEMATIC;
}

BodyType to_cpp_body_type(ce_body_type body) {
    return static_cast<BodyType>(body);
}

MechanicsState to_cpp_mechanics_state(const ce_mechanics_state& state) {
    MechanicsState result{};
    result.body = to_cpp_body_type(state.body);
    result.mass = state.mass;
    result.restitution = state.restitution;
    result.damping = state.damping;
    for (int axis = 0; axis < 3; ++axis) {
        result.lock_linear[axis] = state.lock_linear[axis] != 0;
        result.lock_angular[axis] = state.lock_angular[axis] != 0;
    }
    return result;
}

ce_mechanics_state to_ce_mechanics_state(const MechanicsState& state) {
    ce_mechanics_state result{};
    result.body = static_cast<ce_body_type>(state.body);
    result.mass = state.mass;
    result.restitution = state.restitution;
    result.damping = state.damping;
    for (int axis = 0; axis < 3; ++axis) {
        result.lock_linear[axis] = state.lock_linear[axis] ? 1 : 0;
        result.lock_angular[axis] = state.lock_angular[axis] ? 1 : 0;
    }
    return result;
}

MoveInput to_cpp_move_input(const ce_move_input& input) {
    MoveInput result{};
    result.velocity = ktm::fvec3{input.velocity.x, input.velocity.y, input.velocity.z};
    result.dt = input.dt;
    result.jump = input.jump != 0;
    result.turn = input.turn != 0;
    result.facing = input.facing;
    return result;
}

ce_move_state to_ce_move_state(const MoveState& state) {
    ce_move_state result{};
    result.valid = state.valid ? 1 : 0;
    result.in_flight = state.in_flight ? 1 : 0;
    result.status = static_cast<ce_status>(state.status);
    result.position = ce_vec3{state.position.x, state.position.y, state.position.z};
    result.normal = ce_vec3{state.normal.x, state.normal.y, state.normal.z};
    result.rotation = ce_vec3{state.rotation.x, state.rotation.y, state.rotation.z};
    result.grounded = state.grounded ? 1 : 0;
    result.ceiling = state.ceiling ? 1 : 0;
    result.collided = state.collided ? 1 : 0;
    return result;
}

ce_aabb to_ce_aabb(const Aabb& value) {
    return ce_aabb{
        ce_vec3{value.min.x, value.min.y, value.min.z},
        ce_vec3{value.max.x, value.max.y, value.max.z},
    };
}

void to_ce_animation_state(const AnimationState& state, ce_animation_state* out) {
    out->clip_count = static_cast<uint32_t>(state.clips.size());
    out->time_seconds = state.time_seconds;
    out->transition_weight = state.transition_weight;
    out->speed_scale = state.speed_scale;
    out->paused = state.paused ? 1 : 0;
    out->loop = state.loop ? 1 : 0;
    out->finished = state.finished ? 1 : 0;
}

ce_status find_actor(ce_scene scene_handle, ce_actor actor_handle, Scene& out_scene,
                     Actor& out_actor) {
    const ce_status status = CApi::lookup_scene(scene_handle, out_scene);
    if (status != CE_OK) return status;
    if (actor_handle.bits == 0) {
        return CApi::fail(CE_INVALID_ARGUMENT, "actor handle is invalid");
    }
    std::uint64_t sdk_actor = 0;
    if (!CApi::object_registry().find_actor(actor_handle.bits, scene_handle.bits, sdk_actor)) {
        return CApi::fail(CE_NOT_FOUND, "actor handle was not found in this scene");
    }
    out_actor = out_scene.actor(ActorId{sdk_actor});
    if (!out_actor) {
        CApi::object_registry().remove_actor(actor_handle.bits);
        return CApi::fail(CE_NOT_FOUND, "actor handle is stale");
    }
    return CE_OK;
}

}  // namespace

ce_status ce_actor_create(ce_scene scene_handle, const ce_actor_desc* desc,
                          ce_actor* out_actor) {
    return CApi::guarded([&]() -> ce_status {
        if (desc == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "actor descriptor is required");
        }
        if (out_actor == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "actor output is required");
        }
        *out_actor = ce_actor{0};
        const ce_status header_status =
            CApi::check_header(&desc->header, offsetof(ce_actor_desc, has_mechanics));
        if (header_status != CE_OK) return header_status;
        if (desc->name == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "actor name is required");
        }
        if (desc->guid == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "actor guid is required");
        }
        if (desc->has_geometry != 0) {
            const ce_status geometry_status =
                CApi::check_header(&desc->geometry.header, sizeof(ce_geometry_desc));
            if (geometry_status != CE_OK) return geometry_status;
            if (desc->geometry.model == nullptr) {
                return CApi::fail(CE_INVALID_ARGUMENT, "geometry model path is required");
            }
        }

        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;

        ActorDesc actor_desc{};
        corona_actor_desc_default(&actor_desc);
        actor_desc.name = desc->name;
        actor_desc.guid = desc->guid;
        actor_desc.transform = to_cpp_transform(desc->transform);
        actor_desc.visible = desc->visible != 0;
        if (desc->has_geometry != 0) {
            GeometryDesc geometry{};
            corona_geometry_desc_default(&geometry);
            geometry.model = desc->geometry.model;
            if (desc->geometry.model_handle.bits != 0) {
                std::uint64_t sdk_model = 0;
                if (!CApi::object_registry().find_model(desc->geometry.model_handle.bits,
                                                        scene_handle.bits, sdk_model)) {
                    return CApi::fail(CE_NOT_FOUND, "model handle was not found in this scene");
                }
                geometry.model_id = sdk_model;
            }
            geometry.import_flags = desc->geometry.import_flags;
            geometry.scale = desc->geometry.scale;
            actor_desc.geometry = geometry;
        }
        if (desc->header.size >= offsetof(ce_actor_desc, has_mechanics) +
                                      sizeof(desc->has_mechanics) &&
            desc->has_mechanics != 0) {
            if (desc->header.size < offsetof(ce_actor_desc, mechanics) +
                                         sizeof(ce_mechanics_desc)) {
                return CApi::fail(CE_INVALID_ARGUMENT, "actor mechanics descriptor is missing");
            }
            const ce_status mechanics_status =
                CApi::check_header(&desc->mechanics.header, sizeof(ce_mechanics_desc));
            if (mechanics_status != CE_OK) return mechanics_status;
            if (!valid_body_type(desc->mechanics.body)) {
                return CApi::fail(CE_INVALID_ARGUMENT, "mechanics body type is invalid");
            }
            MechanicsDesc mechanics{};
            corona_mechanics_desc_default(&mechanics);
            mechanics.body = to_cpp_body_type(desc->mechanics.body);
            mechanics.mass = desc->mechanics.mass;
            mechanics.restitution = desc->mechanics.restitution;
            mechanics.damping = desc->mechanics.damping;
            for (int axis = 0; axis < 3; ++axis) {
                mechanics.lock_linear[axis] = desc->mechanics.lock_linear[axis] != 0;
                mechanics.lock_angular[axis] = desc->mechanics.lock_angular[axis] != 0;
            }
            actor_desc.mechanics = mechanics;
        }
        if (desc->header.size >= offsetof(ce_actor_desc, material_count) +
                                      sizeof(desc->material_count) &&
            desc->material_count != 0) {
            if (desc->materials == nullptr) {
                return CApi::fail(CE_INVALID_ARGUMENT, "actor materials are required");
            }
            actor_desc.materials.reserve(desc->material_count);
            for (size_t index = 0; index < desc->material_count; ++index) {
                if (!CApi::valid_material_override(desc->materials[index])) {
                    return CApi::fail(CE_INVALID_ARGUMENT, "actor material override is invalid");
                }
                actor_desc.materials.push_back(
                    CApi::to_cpp_material_override(desc->materials[index]));
            }
        }
        if (desc->header.size >= offsetof(ce_actor_desc, has_appearance) +
                                      sizeof(desc->has_appearance) &&
            desc->has_appearance != 0) {
            if (desc->header.size < offsetof(ce_actor_desc, appearance) +
                                         sizeof(desc->appearance)) {
                return CApi::fail(CE_INVALID_ARGUMENT, "actor appearance descriptor is missing");
            }
            if (!CApi::valid_principled_desc(desc->appearance)) {
                return CApi::fail(CE_INVALID_ARGUMENT, "actor appearance is invalid");
            }
            actor_desc.appearance = CApi::to_cpp_principled_desc(desc->appearance);
        }

        Result<Actor> created = scene.create_actor(actor_desc);
        if (!created) return CApi::fail_status(created.status(), "create_actor");
        Actor actor = std::move(created).value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().get_or_add_actor(scene_handle.bits, actor.id().bits);
        } catch (...) {
            (void)scene.destroy_actor(actor);
            return CApi::fail(CE_INTERNAL, "actor registry allocation failed");
        }
        out_actor->bits = handle;
        return CE_OK;
    });
}

ce_status ce_actor_destroy(ce_scene scene_handle, ce_actor actor_handle) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const Status destroyed = scene.destroy_actor(actor);
        if (destroyed == Status::Ok || destroyed == Status::StaleHandle ||
            destroyed == Status::NotFound) {
            CApi::object_registry().remove_actor(actor_handle.bits);
        }
        return CApi::fail_status(destroyed, "destroy_actor");
    });
}

ce_status ce_actor_get_transform(ce_scene scene_handle, ce_actor actor_handle,
                                 ce_transform* out_transform) {
    return CApi::guarded([&]() -> ce_status {
        if (out_transform == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "transform output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_transform = to_ce_transform(actor.transform());
        return CE_OK;
    });
}

ce_status ce_actor_set_transform(ce_scene scene_handle, ce_actor actor_handle,
                                 const ce_transform* transform) {
    return CApi::guarded([&]() -> ce_status {
        if (transform == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "transform is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.set_transform(to_cpp_transform(*transform)),
                                 "actor set_transform");
    });
}

ce_status ce_actor_name(ce_scene scene_handle, ce_actor actor_handle, char* buffer,
                        size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::copy_text(actor.name(), buffer, inout_size);
    });
}

ce_status ce_actor_set_name(ce_scene scene_handle, ce_actor actor_handle, const char* name) {
    return CApi::guarded([&]() -> ce_status {
        if (name == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "actor name is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.set_name(name), "actor set_name");
    });
}

ce_status ce_actor_guid(ce_scene scene_handle, ce_actor actor_handle, char* buffer,
                        size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::copy_text(actor.guid(), buffer, inout_size);
    });
}

ce_status ce_actor_model_path(ce_scene scene_handle, ce_actor actor_handle, char* buffer,
                              size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::copy_text(actor.model_path(), buffer, inout_size);
    });
}

ce_status ce_actor_asset_state(ce_scene scene_handle, ce_actor actor_handle,
                               ce_asset_state* out_state) {
    return CApi::guarded([&]() -> ce_status {
        if (out_state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "asset state output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_state = static_cast<ce_asset_state>(actor.asset_state());
        return CE_OK;
    });
}

ce_status ce_actor_visible(ce_scene scene_handle, ce_actor actor_handle, uint8_t* out_visible) {
    return CApi::guarded([&]() -> ce_status {
        if (out_visible == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "visibility output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_visible = actor.visible() ? 1 : 0;
        return CE_OK;
    });
}

ce_status ce_actor_set_visible(ce_scene scene_handle, ce_actor actor_handle,
                               uint8_t visible) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.set_visible(visible != 0), "actor set_visible");
    });
}

ce_status ce_actor_get_mechanics(ce_scene scene_handle, ce_actor actor_handle,
                                 ce_mechanics_state* out_state) {
    return CApi::guarded([&]() -> ce_status {
        if (out_state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "mechanics state output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_state = to_ce_mechanics_state(actor.mechanics());
        return CE_OK;
    });
}

ce_status ce_actor_set_mechanics(ce_scene scene_handle, ce_actor actor_handle,
                                 const ce_mechanics_state* state) {
    return CApi::guarded([&]() -> ce_status {
        if (state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "mechanics state is required");
        }
        if (!valid_body_type(state->body)) {
            return CApi::fail(CE_INVALID_ARGUMENT, "mechanics body type is invalid");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.set_mechanics(to_cpp_mechanics_state(*state)),
                                 "actor set_mechanics");
    });
}

ce_status ce_actor_has_body(ce_scene scene_handle, ce_actor actor_handle,
                            uint8_t* out_has_body) {
    return CApi::guarded([&]() -> ce_status {
        if (out_has_body == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "has-body output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_has_body = actor.has_body() ? 1 : 0;
        return CE_OK;
    });
}

ce_status ce_actor_get_bounds(ce_scene scene_handle, ce_actor actor_handle,
                              ce_aabb* out_bounds) {
    return CApi::guarded([&]() -> ce_status {
        if (out_bounds == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "bounds output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_bounds = to_ce_aabb(actor.bounds());
        return CE_OK;
    });
}

ce_status ce_actor_get_matrix(ce_scene scene_handle, ce_actor actor_handle,
                              ce_mat4* out_matrix) {
    return CApi::guarded([&]() -> ce_status {
        if (out_matrix == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "matrix output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_matrix = to_ce_matrix(actor.matrix());
        return CE_OK;
    });
}

ce_status ce_actor_set_matrix(ce_scene scene_handle, ce_actor actor_handle,
                              const ce_mat4* matrix) {
    return CApi::guarded([&]() -> ce_status {
        if (matrix == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "matrix is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.set_matrix(to_cpp_matrix(*matrix)),
                                 "actor set_matrix");
    });
}

ce_status ce_actor_material_count(ce_scene scene_handle, ce_actor actor_handle,
                                  uint32_t* out_count) {
    return CApi::guarded([&]() -> ce_status {
        if (out_count == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "material count output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_count = actor.material_count();
        return CE_OK;
    });
}

ce_status ce_actor_material_get(ce_scene scene_handle, ce_actor actor_handle,
                                uint32_t index, ce_material_state* out_state) {
    return CApi::guarded([&]() -> ce_status {
        if (out_state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "material state output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        if (index >= actor.material_count()) {
            return CApi::fail(CE_NOT_FOUND, "material index is out of range");
        }
        *out_state = CApi::to_ce_material_state(actor.material(index));
        return CE_OK;
    });
}

ce_status ce_actor_material_name(ce_scene scene_handle, ce_actor actor_handle,
                                 uint32_t index, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        if (index >= actor.material_count()) {
            return CApi::fail(CE_NOT_FOUND, "material index is out of range");
        }
        return CApi::copy_text(actor.material(index).name, buffer, inout_size);
    });
}

ce_status ce_actor_material_override_get(ce_scene scene_handle, ce_actor actor_handle,
                                         uint32_t index,
                                         ce_material_override* out_override) {
    return CApi::guarded([&]() -> ce_status {
        if (out_override == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "material override output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const std::vector<MaterialOverride> overrides = actor.material_overrides();
        if (index >= overrides.size()) {
            return CApi::fail(CE_NOT_FOUND, "material override index is out of range");
        }
        CApi::to_ce_material_override(overrides[index], out_override);
        return CE_OK;
    });
}

ce_status ce_actor_material_override_name(ce_scene scene_handle, ce_actor actor_handle,
                                          uint32_t index, char* buffer,
                                          size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const std::vector<MaterialOverride> overrides = actor.material_overrides();
        if (index >= overrides.size()) {
            return CApi::fail(CE_NOT_FOUND, "material override index is out of range");
        }
        return CApi::copy_text(overrides[index].name, buffer, inout_size);
    });
}

ce_status ce_actor_set_material_overrides(ce_scene scene_handle, ce_actor actor_handle,
                                          const ce_material_override* overrides,
                                          uint32_t count) {
    return CApi::guarded([&]() -> ce_status {
        if (count != 0 && overrides == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "material overrides are required");
        }
        for (uint32_t index = 0; index < count; ++index) {
            if (!CApi::valid_material_override(overrides[index])) {
                return CApi::fail(CE_INVALID_ARGUMENT, "material override is invalid");
            }
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        std::vector<MaterialOverride> converted;
        converted.reserve(count);
        for (uint32_t index = 0; index < count; ++index) {
            converted.push_back(CApi::to_cpp_material_override(overrides[index]));
        }
        return CApi::fail_status(
            actor.set_material_overrides(
                std::span<const MaterialOverride>(converted.data(), converted.size())),
            "actor set_material_overrides");
    });
}

ce_status ce_actor_animation_state(ce_scene scene_handle, ce_actor actor_handle,
                                   ce_animation_state* out_state) {
    return CApi::guarded([&]() -> ce_status {
        if (out_state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "animation state output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        to_ce_animation_state(actor.animation_state(), out_state);
        return CE_OK;
    });
}

ce_status ce_actor_animation_current_clip(ce_scene scene_handle, ce_actor actor_handle,
                                          char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.current_clip, buffer, inout_size);
    });
}

ce_status ce_actor_animation_target_clip(ce_scene scene_handle, ce_actor actor_handle,
                                         char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.target_clip, buffer, inout_size);
    });
}

ce_status ce_actor_animation_load_status(ce_scene scene_handle, ce_actor actor_handle,
                                         char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.load_status, buffer, inout_size);
    });
}

ce_status ce_actor_animation_load_error(ce_scene scene_handle, ce_actor actor_handle,
                                        char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.load_error, buffer, inout_size);
    });
}

ce_status ce_actor_animation_clip_count(ce_scene scene_handle, ce_actor actor_handle,
                                        uint32_t* out_count) {
    return CApi::guarded([&]() -> ce_status {
        if (out_count == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "clip count output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_count = static_cast<uint32_t>(actor.animation_state().clips.size());
        return CE_OK;
    });
}

ce_status ce_actor_animation_clip_info(ce_scene scene_handle, ce_actor actor_handle,
                                       uint32_t index, ce_animation_clip_info* out_info) {
    return CApi::guarded([&]() -> ce_status {
        if (out_info == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "clip info output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const AnimationState state = actor.animation_state();
        if (index >= state.clips.size()) {
            return CApi::fail(CE_NOT_FOUND, "animation clip index is out of range");
        }
        out_info->duration_seconds = state.clips[index].duration_seconds;
        return CE_OK;
    });
}

ce_status ce_actor_animation_clip_id(ce_scene scene_handle, ce_actor actor_handle,
                                     uint32_t index, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const AnimationState state = actor.animation_state();
        if (index >= state.clips.size()) {
            return CApi::fail(CE_NOT_FOUND, "animation clip index is out of range");
        }
        return CApi::copy_text(state.clips[index].id, buffer, inout_size);
    });
}

ce_status ce_actor_animation_clip_name(ce_scene scene_handle, ce_actor actor_handle,
                                       uint32_t index, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        const AnimationState state = actor.animation_state();
        if (index >= state.clips.size()) {
            return CApi::fail(CE_NOT_FOUND, "animation clip index is out of range");
        }
        return CApi::copy_text(state.clips[index].name, buffer, inout_size);
    });
}

ce_status ce_actor_play_animation(ce_scene scene_handle, ce_actor actor_handle,
                                  const char* clip, float blend_seconds) {
    return CApi::guarded([&]() -> ce_status {
        if (clip == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "animation clip is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.play_animation(clip, blend_seconds),
                                 "actor play_animation");
    });
}

ce_status ce_actor_pause_animation(ce_scene scene_handle, ce_actor actor_handle,
                                   uint8_t paused) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.pause_animation(paused != 0),
                                 "actor pause_animation");
    });
}

ce_status ce_actor_stop_animation(ce_scene scene_handle, ce_actor actor_handle) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.stop_animation(), "actor stop_animation");
    });
}

ce_status ce_actor_set_animation_speed(ce_scene scene_handle, ce_actor actor_handle,
                                       float speed) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.set_animation_speed(speed),
                                 "actor set_animation_speed");
    });
}

ce_status ce_actor_set_animation_loop(ce_scene scene_handle, ce_actor actor_handle,
                                      uint8_t loop) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.set_animation_loop(loop != 0),
                                 "actor set_animation_loop");
    });
}

ce_status ce_actor_move(ce_scene scene_handle, ce_actor actor_handle,
                        const ce_move_input* input) {
    return CApi::guarded([&]() -> ce_status {
        if (input == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "move input is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.move(to_cpp_move_input(*input)), "actor move");
    });
}

ce_status ce_actor_get_move_state(ce_scene scene_handle, ce_actor actor_handle,
                                  ce_move_state* out_state) {
    return CApi::guarded([&]() -> ce_status {
        if (out_state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "move state output is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        *out_state = to_ce_move_state(actor.move_state());
        return CE_OK;
    });
}

ce_status ce_actor_set_foot_plant(ce_scene scene_handle, ce_actor actor_handle,
                                  const char* bone, int32_t chain_length, float damping,
                                  float weight_decay) {
    return CApi::guarded([&]() -> ce_status {
        if (bone == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "bone name is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(
            actor.set_foot_plant(bone, chain_length, damping, weight_decay),
            "actor set_foot_plant");
    });
}

ce_status ce_actor_clear_foot_plant(ce_scene scene_handle, ce_actor actor_handle,
                                    const char* bone) {
    return CApi::guarded([&]() -> ce_status {
        if (bone == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "bone name is required");
        }
        Scene scene;
        Actor actor;
        const ce_status status = find_actor(scene_handle, actor_handle, scene, actor);
        if (status != CE_OK) return status;
        return CApi::fail_status(actor.clear_foot_plant(bone), "actor clear_foot_plant");
    });
}
