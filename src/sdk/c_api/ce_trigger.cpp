#include "ce_internal.h"

#include <vector>

using namespace Corona::Sdk;

namespace {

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

ce_status find_events(ce_trigger_events events_handle,
                      std::vector<TriggerEvent>& out_events) {
    if (events_handle.bits == 0) {
        return CApi::fail(CE_INVALID_ARGUMENT, "trigger events handle is invalid");
    }
    if (!CApi::trigger_events_registry().find(events_handle.bits, out_events)) {
        return CApi::fail(CE_NOT_FOUND, "trigger events handle was not found");
    }
    return CE_OK;
}

}  // namespace

ce_status ce_scene_create_trigger(ce_scene scene_handle, ce_actor target_handle,
                                  float radius, const char* name,
                                  ce_trigger* out_trigger) {
    return CApi::guarded([&]() -> ce_status {
        if (out_trigger == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "trigger output is required");
        }
        if (name == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "trigger name is required");
        }
        *out_trigger = ce_trigger{0};
        Scene scene;
        Actor target;
        const ce_status actor_status = find_actor(scene_handle, target_handle, scene, target);
        if (actor_status != CE_OK) return actor_status;

        Result<TriggerId> created = scene.create_trigger(target, radius, name);
        if (!created) return CApi::fail_status(created.status(), "create_trigger");
        const TriggerId id = created.value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().add_trigger(scene_handle.bits, id);
        } catch (...) {
            (void)scene.destroy_trigger(id);
            return CApi::fail(CE_INTERNAL, "trigger registry allocation failed");
        }
        out_trigger->bits = handle;
        return CE_OK;
    });
}

ce_status ce_scene_destroy_trigger(ce_scene scene_handle, ce_trigger trigger_handle) {
    return CApi::guarded([&]() -> ce_status {
        if (trigger_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "trigger handle is invalid");
        }
        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;
        std::uint64_t sdk_trigger = 0;
        if (!CApi::object_registry().find_trigger(trigger_handle.bits, scene_handle.bits,
                                                  sdk_trigger)) {
            return CApi::fail(CE_NOT_FOUND, "trigger handle was not found in this scene");
        }
        const Status destroyed = scene.destroy_trigger(TriggerId{sdk_trigger});
        if (destroyed == Status::Ok || destroyed == Status::NotFound) {
            CApi::object_registry().remove_trigger(trigger_handle.bits);
        }
        return CApi::fail_status(destroyed, "destroy_trigger");
    });
}

ce_status ce_scene_poll_triggers(ce_scene scene_handle, ce_actor observer_handle,
                                 ce_trigger_events* out_events) {
    return CApi::guarded([&]() -> ce_status {
        if (out_events == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "trigger events output is required");
        }
        *out_events = ce_trigger_events{0};
        Scene scene;
        Actor observer;
        const ce_status actor_status =
            find_actor(scene_handle, observer_handle, scene, observer);
        if (actor_status != CE_OK) return actor_status;
        std::vector<TriggerEvent> events = scene.poll_triggers(observer);
        out_events->bits = CApi::trigger_events_registry().add(std::move(events));
        return CE_OK;
    });
}

ce_status ce_trigger_events_count(ce_trigger_events events_handle, size_t* out_count) {
    return CApi::guarded([&]() -> ce_status {
        if (out_count == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "trigger event count output is required");
        }
        std::vector<TriggerEvent> events;
        const ce_status status = find_events(events_handle, events);
        if (status != CE_OK) return status;
        *out_count = events.size();
        return CE_OK;
    });
}

ce_status ce_trigger_events_get(ce_trigger_events events_handle, size_t index,
                                ce_trigger_event* out_event) {
    return CApi::guarded([&]() -> ce_status {
        if (out_event == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "trigger event output is required");
        }
        std::vector<TriggerEvent> events;
        const ce_status status = find_events(events_handle, events);
        if (status != CE_OK) return status;
        if (index >= events.size()) {
            return CApi::fail(CE_NOT_FOUND, "trigger event index is out of range");
        }
        out_event->id = events[index].id;
        out_event->entered = events[index].entered ? 1 : 0;
        return CE_OK;
    });
}

ce_status ce_trigger_events_name(ce_trigger_events events_handle, size_t index,
                                 char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        std::vector<TriggerEvent> events;
        const ce_status status = find_events(events_handle, events);
        if (status != CE_OK) return status;
        if (index >= events.size()) {
            return CApi::fail(CE_NOT_FOUND, "trigger event index is out of range");
        }
        return CApi::copy_text(events[index].name, buffer, inout_size);
    });
}

ce_status ce_trigger_events_target(ce_trigger_events events_handle, size_t index,
                                   char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        std::vector<TriggerEvent> events;
        const ce_status status = find_events(events_handle, events);
        if (status != CE_OK) return status;
        if (index >= events.size()) {
            return CApi::fail(CE_NOT_FOUND, "trigger event index is out of range");
        }
        return CApi::copy_text(events[index].target, buffer, inout_size);
    });
}

ce_status ce_trigger_events_release(ce_trigger_events events_handle) {
    return CApi::guarded([&]() -> ce_status {
        if (events_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "trigger events handle is invalid");
        }
        if (!CApi::trigger_events_registry().remove(events_handle.bits)) {
            return CApi::fail(CE_NOT_FOUND, "trigger events handle was not found");
        }
        return CE_OK;
    });
}
