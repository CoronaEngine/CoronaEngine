#include "internal.h"

#include <cstddef>
#include <span>
#include <utility>
#include <vector>

using namespace Corona::Sdk;

namespace {

transform_data to_abi_transform(const Transform& value) {
    return transform_data{
        vec3{value.position.x, value.position.y, value.position.z},
        euler_radians{value.rotation.pitch, value.rotation.yaw, value.rotation.roll},
        vec3{value.scale.x, value.scale.y, value.scale.z},
    };
}

Transform to_cpp_transform(const transform_data& value) {
    Transform transform{};
    transform.position = ktm::fvec3{value.position.x, value.position.y, value.position.z};
    transform.rotation = EulerRadians{value.rotation.pitch, value.rotation.yaw,
                                      value.rotation.roll};
    transform.scale = ktm::fvec3{value.scale.x, value.scale.y, value.scale.z};
    return transform;
}

ktm::fmat4x4 to_cpp_matrix(const mat4& value) {
    ktm::fmat4x4 matrix = ktm::fmat4x4::from_eye();
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            matrix[column][row] = value.m[column * 4 + row];
        }
    }
    return matrix;
}

mat4 to_abi_matrix(const ktm::fmat4x4& matrix) {
    mat4 result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            result.m[column * 4 + row] = matrix[column][row];
        }
    }
    return result;
}

bool valid_body_type(body_type body) {
    return body <= BODY_KINEMATIC;
}

BodyType to_cpp_body_type(body_type body) {
    return static_cast<BodyType>(body);
}

MechanicsState to_cpp_mechanics_state(const mechanics_state& state) {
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

mechanics_state to_abi_mechanics_state(const MechanicsState& state) {
    mechanics_state result{};
    result.body = static_cast<body_type>(state.body);
    result.mass = state.mass;
    result.restitution = state.restitution;
    result.damping = state.damping;
    for (int axis = 0; axis < 3; ++axis) {
        result.lock_linear[axis] = state.lock_linear[axis] ? 1 : 0;
        result.lock_angular[axis] = state.lock_angular[axis] ? 1 : 0;
    }
    return result;
}

MoveInput to_cpp_move_input(const move_input& input) {
    MoveInput result{};
    result.velocity = ktm::fvec3{input.velocity.x, input.velocity.y, input.velocity.z};
    result.dt = input.dt;
    result.jump = input.jump != 0;
    result.turn = input.turn != 0;
    result.facing = input.facing;
    return result;
}

move_state to_abi_move_state(const MoveState& state) {
    move_state result{};
    result.valid = state.valid ? 1 : 0;
    result.in_flight = state.in_flight ? 1 : 0;
    result.status = static_cast<abi_status>(state.status);
    result.position = vec3{state.position.x, state.position.y, state.position.z};
    result.normal = vec3{state.normal.x, state.normal.y, state.normal.z};
    result.rotation = vec3{state.rotation.x, state.rotation.y, state.rotation.z};
    result.grounded = state.grounded ? 1 : 0;
    result.ceiling = state.ceiling ? 1 : 0;
    result.collided = state.collided ? 1 : 0;
    return result;
}

aabb to_abi_aabb(const Aabb& value) {
    return aabb{
        vec3{value.min.x, value.min.y, value.min.z},
        vec3{value.max.x, value.max.y, value.max.z},
    };
}

void to_abi_animation_state(const AnimationState& state, animation_state* out) {
    out->clip_count = static_cast<uint32_t>(state.clips.size());
    out->time_seconds = state.time_seconds;
    out->transition_weight = state.transition_weight;
    out->speed_scale = state.speed_scale;
    out->paused = state.paused ? 1 : 0;
    out->loop = state.loop ? 1 : 0;
    out->finished = state.finished ? 1 : 0;
}

abi_status find_actor(scene_handle scene_id, actor_handle actor_id, Scene& out_scene,
                     Actor& out_actor) {
    const abi_status status = CApi::lookup_scene(scene_id, out_scene);
    if (status != ABI_OK) return status;
    if (actor_id.bits == 0) {
        return CApi::fail(ABI_INVALID_ARGUMENT, "actor handle is invalid");
    }
    std::uint64_t sdk_actor = 0;
    if (!CApi::object_registry().find_actor(actor_id.bits, scene_id.bits, sdk_actor)) {
        return CApi::fail(ABI_NOT_FOUND, "actor handle was not found in this scene");
    }
    out_actor = out_scene.actor(ActorId{sdk_actor});
    if (!out_actor) {
        CApi::object_registry().remove_actor(actor_id.bits);
        return CApi::fail(ABI_NOT_FOUND, "actor handle is stale");
    }
    return ABI_OK;
}

}  // namespace

abi_status actor_create(scene_handle scene_id, const actor_desc* desc,
                          actor_handle* out_actor) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor descriptor is required");
        }
        if (out_actor == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor output is required");
        }
        *out_actor = actor_handle{0};
        const abi_status header_status =
            CApi::check_header(&desc->header, offsetof(actor_desc, has_mechanics));
        if (header_status != ABI_OK) return header_status;
        if (desc->name == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor name is required");
        }
        if (desc->guid == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor guid is required");
        }
        if (desc->has_geometry != 0) {
            const abi_status geometry_status =
                CApi::check_header(&desc->geometry.header, sizeof(geometry_desc));
            if (geometry_status != ABI_OK) return geometry_status;
            if (desc->geometry.model == nullptr) {
                return CApi::fail(ABI_INVALID_ARGUMENT, "geometry model path is required");
            }
        }

        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;

        ActorDesc native_desc{};
        corona_actor_desc_default(&native_desc);
        native_desc.name = desc->name;
        native_desc.guid = desc->guid;
        native_desc.transform = to_cpp_transform(desc->transform);
        native_desc.visible = desc->visible != 0;
        if (desc->has_geometry != 0) {
            GeometryDesc geometry{};
            corona_geometry_desc_default(&geometry);
            geometry.model = desc->geometry.model;
            if (desc->geometry.model_handle.bits != 0) {
                std::uint64_t sdk_model = 0;
                if (!CApi::object_registry().find_model(desc->geometry.model_handle.bits,
                                                        scene_id.bits, sdk_model)) {
                    return CApi::fail(ABI_NOT_FOUND, "model handle was not found in this scene");
                }
                geometry.model_id = sdk_model;
            }
            geometry.import_flags = desc->geometry.import_flags;
            geometry.scale = desc->geometry.scale;
            native_desc.geometry = geometry;
        }
        if (desc->header.size >= offsetof(actor_desc, has_mechanics) +
                                      sizeof(desc->has_mechanics) &&
            desc->has_mechanics != 0) {
            if (desc->header.size < offsetof(actor_desc, mechanics) +
                                         sizeof(mechanics_desc)) {
                return CApi::fail(ABI_INVALID_ARGUMENT, "actor mechanics descriptor is missing");
            }
            const abi_status mechanics_status =
                CApi::check_header(&desc->mechanics.header, sizeof(mechanics_desc));
            if (mechanics_status != ABI_OK) return mechanics_status;
            if (!valid_body_type(desc->mechanics.body)) {
                return CApi::fail(ABI_INVALID_ARGUMENT, "mechanics body type is invalid");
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
            native_desc.mechanics = mechanics;
        }
        if (desc->header.size >= offsetof(actor_desc, material_count) +
                                      sizeof(desc->material_count) &&
            desc->material_count != 0) {
            if (desc->materials == nullptr) {
                return CApi::fail(ABI_INVALID_ARGUMENT, "actor materials are required");
            }
            native_desc.materials.reserve(desc->material_count);
            for (size_t index = 0; index < desc->material_count; ++index) {
                if (!CApi::valid_material_override(desc->materials[index])) {
                    return CApi::fail(ABI_INVALID_ARGUMENT, "actor material override is invalid");
                }
                native_desc.materials.push_back(
                    CApi::to_cpp_material_override(desc->materials[index]));
            }
        }
        if (desc->header.size >= offsetof(actor_desc, has_appearance) +
                                      sizeof(desc->has_appearance) &&
            desc->has_appearance != 0) {
            if (desc->header.size < offsetof(actor_desc, appearance) +
                                         sizeof(desc->appearance)) {
                return CApi::fail(ABI_INVALID_ARGUMENT, "actor appearance descriptor is missing");
            }
            if (!CApi::valid_principled_desc(desc->appearance)) {
                return CApi::fail(ABI_INVALID_ARGUMENT, "actor appearance is invalid");
            }
            native_desc.appearance = CApi::to_cpp_principled_desc(desc->appearance);
        }

        Result<Actor> created = scene.create_actor(native_desc);
        if (!created) return CApi::fail_status(created.status(), "create_actor");
        Actor actor = std::move(created).value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().get_or_add_actor(scene_id.bits, actor.id().bits);
        } catch (...) {
            (void)scene.destroy_actor(actor);
            return CApi::fail(ABI_INTERNAL, "actor registry allocation failed");
        }
        out_actor->bits = handle;
        return ABI_OK;
    });
}

abi_status actor_destroy(scene_handle scene_id, actor_handle actor_id) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const Status destroyed = scene.destroy_actor(actor);
        if (destroyed == Status::Ok || destroyed == Status::StaleHandle ||
            destroyed == Status::NotFound) {
            CApi::object_registry().remove_actor(actor_id.bits);
        }
        return CApi::fail_status(destroyed, "destroy_actor");
    });
}

abi_status actor_get_transform(scene_handle scene_id, actor_handle actor_id,
                                 transform_data* out_transform) {
    return CApi::guarded([&]() -> abi_status {
        if (out_transform == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "transform output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_transform = to_abi_transform(actor.transform());
        return ABI_OK;
    });
}

abi_status actor_set_transform(scene_handle scene_id, actor_handle actor_id,
                                 const transform_data* transform) {
    return CApi::guarded([&]() -> abi_status {
        if (transform == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "transform is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.set_transform(to_cpp_transform(*transform)),
                                 "actor set_transform");
    });
}

abi_status actor_name(scene_handle scene_id, actor_handle actor_id, char* buffer,
                        size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::copy_text(actor.name(), buffer, inout_size);
    });
}

abi_status actor_set_name(scene_handle scene_id, actor_handle actor_id, const char* name) {
    return CApi::guarded([&]() -> abi_status {
        if (name == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor name is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.set_name(name), "actor set_name");
    });
}

abi_status actor_guid(scene_handle scene_id, actor_handle actor_id, char* buffer,
                        size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::copy_text(actor.guid(), buffer, inout_size);
    });
}

abi_status actor_model_path(scene_handle scene_id, actor_handle actor_id, char* buffer,
                              size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::copy_text(actor.model_path(), buffer, inout_size);
    });
}

abi_status actor_asset_state(scene_handle scene_id, actor_handle actor_id,
                               asset_state* out_state) {
    return CApi::guarded([&]() -> abi_status {
        if (out_state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "asset state output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_state = static_cast<asset_state>(actor.asset_state());
        return ABI_OK;
    });
}

abi_status actor_visible(scene_handle scene_id, actor_handle actor_id, uint8_t* out_visible) {
    return CApi::guarded([&]() -> abi_status {
        if (out_visible == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "visibility output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_visible = actor.visible() ? 1 : 0;
        return ABI_OK;
    });
}

abi_status actor_set_visible(scene_handle scene_id, actor_handle actor_id,
                               uint8_t visible) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.set_visible(visible != 0), "actor set_visible");
    });
}

abi_status actor_get_mechanics(scene_handle scene_id, actor_handle actor_id,
                                 mechanics_state* out_state) {
    return CApi::guarded([&]() -> abi_status {
        if (out_state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "mechanics state output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_state = to_abi_mechanics_state(actor.mechanics());
        return ABI_OK;
    });
}

abi_status actor_set_mechanics(scene_handle scene_id, actor_handle actor_id,
                                 const mechanics_state* state) {
    return CApi::guarded([&]() -> abi_status {
        if (state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "mechanics state is required");
        }
        if (!valid_body_type(state->body)) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "mechanics body type is invalid");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.set_mechanics(to_cpp_mechanics_state(*state)),
                                 "actor set_mechanics");
    });
}

abi_status actor_has_body(scene_handle scene_id, actor_handle actor_id,
                            uint8_t* out_has_body) {
    return CApi::guarded([&]() -> abi_status {
        if (out_has_body == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "has-body output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_has_body = actor.has_body() ? 1 : 0;
        return ABI_OK;
    });
}

abi_status actor_get_bounds(scene_handle scene_id, actor_handle actor_id,
                              aabb* out_bounds) {
    return CApi::guarded([&]() -> abi_status {
        if (out_bounds == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "bounds output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_bounds = to_abi_aabb(actor.bounds());
        return ABI_OK;
    });
}

abi_status actor_get_matrix(scene_handle scene_id, actor_handle actor_id,
                              mat4* out_matrix) {
    return CApi::guarded([&]() -> abi_status {
        if (out_matrix == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "matrix output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_matrix = to_abi_matrix(actor.matrix());
        return ABI_OK;
    });
}

abi_status actor_set_matrix(scene_handle scene_id, actor_handle actor_id,
                              const mat4* matrix) {
    return CApi::guarded([&]() -> abi_status {
        if (matrix == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "matrix is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.set_matrix(to_cpp_matrix(*matrix)),
                                 "actor set_matrix");
    });
}

abi_status actor_material_count(scene_handle scene_id, actor_handle actor_id,
                                  uint32_t* out_count) {
    return CApi::guarded([&]() -> abi_status {
        if (out_count == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "material count output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_count = actor.material_count();
        return ABI_OK;
    });
}

abi_status actor_material_get(scene_handle scene_id, actor_handle actor_id,
                                uint32_t index, material_state* out_state) {
    return CApi::guarded([&]() -> abi_status {
        if (out_state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "material state output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        if (index >= actor.material_count()) {
            return CApi::fail(ABI_NOT_FOUND, "material index is out of range");
        }
        *out_state = CApi::to_abi_material_state(actor.material(index));
        return ABI_OK;
    });
}

abi_status actor_material_name(scene_handle scene_id, actor_handle actor_id,
                                 uint32_t index, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        if (index >= actor.material_count()) {
            return CApi::fail(ABI_NOT_FOUND, "material index is out of range");
        }
        return CApi::copy_text(actor.material(index).name, buffer, inout_size);
    });
}

abi_status actor_material_override_get(scene_handle scene_id, actor_handle actor_id,
                                         uint32_t index,
                                         material_override* out_override) {
    return CApi::guarded([&]() -> abi_status {
        if (out_override == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "material override output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const std::vector<MaterialOverride> overrides = actor.material_overrides();
        if (index >= overrides.size()) {
            return CApi::fail(ABI_NOT_FOUND, "material override index is out of range");
        }
        CApi::to_abi_material_override(overrides[index], out_override);
        return ABI_OK;
    });
}

abi_status actor_material_override_name(scene_handle scene_id, actor_handle actor_id,
                                          uint32_t index, char* buffer,
                                          size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const std::vector<MaterialOverride> overrides = actor.material_overrides();
        if (index >= overrides.size()) {
            return CApi::fail(ABI_NOT_FOUND, "material override index is out of range");
        }
        return CApi::copy_text(overrides[index].name, buffer, inout_size);
    });
}

abi_status actor_set_material_overrides(scene_handle scene_id, actor_handle actor_id,
                                          const material_override* overrides,
                                          uint32_t count) {
    return CApi::guarded([&]() -> abi_status {
        if (count != 0 && overrides == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "material overrides are required");
        }
        for (uint32_t index = 0; index < count; ++index) {
            if (!CApi::valid_material_override(overrides[index])) {
                return CApi::fail(ABI_INVALID_ARGUMENT, "material override is invalid");
            }
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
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

abi_status actor_animation_state(scene_handle scene_id, actor_handle actor_id,
                                   animation_state* out_state) {
    return CApi::guarded([&]() -> abi_status {
        if (out_state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "animation state output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        to_abi_animation_state(actor.animation_state(), out_state);
        return ABI_OK;
    });
}

abi_status actor_animation_current_clip(scene_handle scene_id, actor_handle actor_id,
                                          char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.current_clip, buffer, inout_size);
    });
}

abi_status actor_animation_target_clip(scene_handle scene_id, actor_handle actor_id,
                                         char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.target_clip, buffer, inout_size);
    });
}

abi_status actor_animation_load_status(scene_handle scene_id, actor_handle actor_id,
                                         char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.load_status, buffer, inout_size);
    });
}

abi_status actor_animation_load_error(scene_handle scene_id, actor_handle actor_id,
                                        char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const AnimationState state = actor.animation_state();
        return CApi::copy_text(state.load_error, buffer, inout_size);
    });
}

abi_status actor_animation_clip_count(scene_handle scene_id, actor_handle actor_id,
                                        uint32_t* out_count) {
    return CApi::guarded([&]() -> abi_status {
        if (out_count == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "clip count output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_count = static_cast<uint32_t>(actor.animation_state().clips.size());
        return ABI_OK;
    });
}

abi_status actor_animation_clip_info(scene_handle scene_id, actor_handle actor_id,
                                       uint32_t index, animation_clip_info* out_info) {
    return CApi::guarded([&]() -> abi_status {
        if (out_info == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "clip info output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const AnimationState state = actor.animation_state();
        if (index >= state.clips.size()) {
            return CApi::fail(ABI_NOT_FOUND, "animation clip index is out of range");
        }
        out_info->duration_seconds = state.clips[index].duration_seconds;
        return ABI_OK;
    });
}

abi_status actor_animation_clip_id(scene_handle scene_id, actor_handle actor_id,
                                     uint32_t index, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const AnimationState state = actor.animation_state();
        if (index >= state.clips.size()) {
            return CApi::fail(ABI_NOT_FOUND, "animation clip index is out of range");
        }
        return CApi::copy_text(state.clips[index].id, buffer, inout_size);
    });
}

abi_status actor_animation_clip_name(scene_handle scene_id, actor_handle actor_id,
                                       uint32_t index, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        const AnimationState state = actor.animation_state();
        if (index >= state.clips.size()) {
            return CApi::fail(ABI_NOT_FOUND, "animation clip index is out of range");
        }
        return CApi::copy_text(state.clips[index].name, buffer, inout_size);
    });
}

abi_status actor_play_animation(scene_handle scene_id, actor_handle actor_id,
                                  const char* clip, float blend_seconds) {
    return CApi::guarded([&]() -> abi_status {
        if (clip == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "animation clip is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.play_animation(clip, blend_seconds),
                                 "actor play_animation");
    });
}

abi_status actor_pause_animation(scene_handle scene_id, actor_handle actor_id,
                                   uint8_t paused) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.pause_animation(paused != 0),
                                 "actor pause_animation");
    });
}

abi_status actor_stop_animation(scene_handle scene_id, actor_handle actor_id) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.stop_animation(), "actor stop_animation");
    });
}

abi_status actor_set_animation_speed(scene_handle scene_id, actor_handle actor_id,
                                       float speed) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.set_animation_speed(speed),
                                 "actor set_animation_speed");
    });
}

abi_status actor_set_animation_loop(scene_handle scene_id, actor_handle actor_id,
                                      uint8_t loop) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.set_animation_loop(loop != 0),
                                 "actor set_animation_loop");
    });
}

abi_status actor_move(scene_handle scene_id, actor_handle actor_id,
                        const move_input* input) {
    return CApi::guarded([&]() -> abi_status {
        if (input == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "move input is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.move(to_cpp_move_input(*input)), "actor move");
    });
}

abi_status actor_get_move_state(scene_handle scene_id, actor_handle actor_id,
                                  move_state* out_state) {
    return CApi::guarded([&]() -> abi_status {
        if (out_state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "move state output is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        *out_state = to_abi_move_state(actor.move_state());
        return ABI_OK;
    });
}

abi_status actor_set_foot_plant(scene_handle scene_id, actor_handle actor_id,
                                  const char* bone, int32_t chain_length, float damping,
                                  float weight_decay) {
    return CApi::guarded([&]() -> abi_status {
        if (bone == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "bone name is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(
            actor.set_foot_plant(bone, chain_length, damping, weight_decay),
            "actor set_foot_plant");
    });
}

abi_status actor_clear_foot_plant(scene_handle scene_id, actor_handle actor_id,
                                    const char* bone) {
    return CApi::guarded([&]() -> abi_status {
        if (bone == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "bone name is required");
        }
        Scene scene;
        Actor actor;
        const abi_status status = find_actor(scene_id, actor_id, scene, actor);
        if (status != ABI_OK) return status;
        return CApi::fail_status(actor.clear_foot_plant(bone), "actor clear_foot_plant");
    });
}
