#include "internal.h"

#include <vector>

using namespace Corona::Sdk;

namespace {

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

abi_status find_events(trigger_events_handle events_handle,
                      std::vector<TriggerEvent>& out_events) {
    if (events_handle.bits == 0) {
        return CApi::fail(ABI_INVALID_ARGUMENT, "trigger events handle is invalid");
    }
    if (!CApi::trigger_events_registry().find(events_handle.bits, out_events)) {
        return CApi::fail(ABI_NOT_FOUND, "trigger events handle was not found");
    }
    return ABI_OK;
}

}  // namespace

abi_status scene_create_trigger(scene_handle scene_id, actor_handle target_handle,
                                  float radius, const char* name,
                                  trigger_handle* out_trigger) {
    return CApi::guarded([&]() -> abi_status {
        if (out_trigger == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "trigger output is required");
        }
        if (name == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "trigger name is required");
        }
        *out_trigger = trigger_handle{0};
        Scene scene;
        Actor target;
        const abi_status actor_status = find_actor(scene_id, target_handle, scene, target);
        if (actor_status != ABI_OK) return actor_status;

        Result<TriggerId> created = scene.create_trigger(target, radius, name);
        if (!created) return CApi::fail_status(created.status(), "create_trigger");
        const TriggerId id = created.value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().add_trigger(scene_id.bits, id);
        } catch (...) {
            (void)scene.destroy_trigger(id);
            return CApi::fail(ABI_INTERNAL, "trigger registry allocation failed");
        }
        out_trigger->bits = handle;
        return ABI_OK;
    });
}

abi_status scene_destroy_trigger(scene_handle scene_id, trigger_handle trigger_id) {
    return CApi::guarded([&]() -> abi_status {
        if (trigger_id.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "trigger handle is invalid");
        }
        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;
        std::uint64_t sdk_trigger = 0;
        if (!CApi::object_registry().find_trigger(trigger_id.bits, scene_id.bits,
                                                  sdk_trigger)) {
            return CApi::fail(ABI_NOT_FOUND, "trigger handle was not found in this scene");
        }
        const Status destroyed = scene.destroy_trigger(TriggerId{sdk_trigger});
        if (destroyed == Status::Ok || destroyed == Status::NotFound) {
            CApi::object_registry().remove_trigger(trigger_id.bits);
        }
        return CApi::fail_status(destroyed, "destroy_trigger");
    });
}

abi_status scene_poll_triggers(scene_handle scene_id, actor_handle observer_handle,
                                 trigger_events_handle* out_events) {
    return CApi::guarded([&]() -> abi_status {
        if (out_events == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "trigger events output is required");
        }
        *out_events = trigger_events_handle{0};
        Scene scene;
        Actor observer;
        const abi_status actor_status =
            find_actor(scene_id, observer_handle, scene, observer);
        if (actor_status != ABI_OK) return actor_status;
        std::vector<TriggerEvent> events = scene.poll_triggers(observer);
        out_events->bits = CApi::trigger_events_registry().add(std::move(events));
        return ABI_OK;
    });
}

abi_status trigger_events_count(trigger_events_handle events_handle, size_t* out_count) {
    return CApi::guarded([&]() -> abi_status {
        if (out_count == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "trigger event count output is required");
        }
        std::vector<TriggerEvent> events;
        const abi_status status = find_events(events_handle, events);
        if (status != ABI_OK) return status;
        *out_count = events.size();
        return ABI_OK;
    });
}

abi_status trigger_events_get(trigger_events_handle events_handle, size_t index,
                                trigger_event* out_event) {
    return CApi::guarded([&]() -> abi_status {
        if (out_event == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "trigger event output is required");
        }
        std::vector<TriggerEvent> events;
        const abi_status status = find_events(events_handle, events);
        if (status != ABI_OK) return status;
        if (index >= events.size()) {
            return CApi::fail(ABI_NOT_FOUND, "trigger event index is out of range");
        }
        out_event->id = events[index].id;
        out_event->entered = events[index].entered ? 1 : 0;
        return ABI_OK;
    });
}

abi_status trigger_events_name(trigger_events_handle events_handle, size_t index,
                                 char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        std::vector<TriggerEvent> events;
        const abi_status status = find_events(events_handle, events);
        if (status != ABI_OK) return status;
        if (index >= events.size()) {
            return CApi::fail(ABI_NOT_FOUND, "trigger event index is out of range");
        }
        return CApi::copy_text(events[index].name, buffer, inout_size);
    });
}

abi_status trigger_events_target(trigger_events_handle events_handle, size_t index,
                                   char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        std::vector<TriggerEvent> events;
        const abi_status status = find_events(events_handle, events);
        if (status != ABI_OK) return status;
        if (index >= events.size()) {
            return CApi::fail(ABI_NOT_FOUND, "trigger event index is out of range");
        }
        return CApi::copy_text(events[index].target, buffer, inout_size);
    });
}

abi_status trigger_events_release(trigger_events_handle events_handle) {
    return CApi::guarded([&]() -> abi_status {
        if (events_handle.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "trigger events handle is invalid");
        }
        if (!CApi::trigger_events_registry().remove(events_handle.bits)) {
            return CApi::fail(ABI_NOT_FOUND, "trigger events handle was not found");
        }
        return ABI_OK;
    });
}
