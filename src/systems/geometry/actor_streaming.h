#pragma once

#include <horizon/core/logging.h>
#include <resource/resource_manager.h>
#include <systems/geometry/actor_cache.h>

#include <algorithm>

namespace Corona::Systems::GeometryInternal {

// Owner thread only. Streaming evicts resources, not the actor or its transform entities.
[[nodiscard]] inline std::optional<Cache::ActorStreamingRecord> capture_streaming_record(
    EntityId scene, EntityId actor) {
    const auto* profiles = find_profiles(actor);
    const auto* path = find_model_path(actor);
    const auto* streaming = find_streaming(actor);
    if (!find_actor(actor) || !profiles || !path || (streaming && streaming->pinned)) {
        return std::nullopt;
    }

    Cache::ActorStreamingRecord record;
    record.scene = scene;
    record.actor = actor;
    record.model_path = path->value;
    record.profile_handles = profiles->handles;
    record.geometry_handles = SharedDataHub::instance().resolve_actor_geometry_handles(actor);
    for (auto handle : record.geometry_handles) {
        const auto* geometry = find_geometry(handle);
        if (!geometry) continue;
        const auto* resource = find_model_resource(geometry->model_resource_handle);
        if (resource && resource->model_id != 0 &&
            std::find(record.resource_ids.begin(), record.resource_ids.end(), resource->model_id) ==
                record.resource_ids.end()) {
            record.resource_ids.push_back(resource->model_id);
        }
    }

    bool have_body = false;
    bool have_visibility = false;
    for (auto handle : record.profile_handles) {
        const auto* profile = find_profile(handle);
        if (!profile) continue;
        if (!have_body) {
            if (const auto* body = find_mechanics(profile->mechanics_handle)) {
                record.body_type = body->body_type;
                have_body = true;
            }
        }
        if (!have_visibility) {
            if (const auto* visibility = find_visibility(profile->optics_handle)) {
                record.optics_visible = visibility->visible;
                have_visibility = true;
            }
        }
    }
    return record;
}

inline void evict_streaming_resources(const Cache::ActorStreamingRecord& record, bool gpu_only) {
    if (gpu_only) return;
    auto& resources = Resource::ResourceManager::get_instance();
    for (auto rid : record.resource_ids) {
        const auto result = resources.try_evict(rid);
        if (result.success) {
            CFW_LOG_NOTICE("[GeometrySystem] Cascade evicted resource {} ({} bytes) for actor {}",
                           rid, result.bytes_freed, record.actor);
        }
    }
}

inline void restore_streaming_flags(EntityId actor, const Cache::ActorStreamingRecord& record) {
    const auto* profiles = find_profiles(actor);
    if (!profiles || record.actor != actor) return;
    for (auto handle : profiles->handles) {
        const auto* profile = find_profile(handle);
        if (!profile) continue;
        if (auto* body = find_mechanics(profile->mechanics_handle)) {
            body->body_type = record.body_type;
        }
        if (auto* visibility = find_visibility(profile->optics_handle)) {
            visibility->visible = record.optics_visible;
        }
    }
}

}  // namespace Corona::Systems::GeometryInternal
