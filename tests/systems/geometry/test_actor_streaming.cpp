#include <ecs/structural_commands.h>
#include <resource/resource.h>
#include <systems/geometry/actor_streaming.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>

namespace {

int failures = 0;
void check(bool ok, const char* expression, int line) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
}
#define CHECK(expr) check((expr), #expr, __LINE__)

void round_trip(Corona::Cache::ActorCache& cache, bool with_body, bool gpu_only) {
    using namespace Corona;
    using namespace Corona::Systems::GeometryInternal;
    auto& resources = Resource::ResourceManager::get_instance();
    constexpr std::uint64_t model_id = 7654321;
    CHECK(resources.add_resource(model_id, std::make_shared<Resource::IResource>("mesh"), 256));
    Ecs::CreateActorBundlePayload bundle{};
    bundle.create_mechanics = with_body;
    bundle.model_id = model_id;
    bundle.model_path.value = "mesh";
    bundle.transform.position.x = 3.0f;
    const auto handles = Ecs::request_create_actor_bundle(std::move(bundle));
    auto& hub = SharedDataHub::instance();
    hub.apply_pending_transform_updates();
    hub.publish_transform_snapshot();
    // Cover both the SDK device links and a profile that also links geometry directly.
    if (with_body) find_profile(handles.profile)->geometry_handle = handles.geometry;
    const auto count = Ecs::view<ModelTransform>().size();
    for (int cycle = 0; cycle < 2; ++cycle) {
        const auto record = capture_streaming_record(1, handles.actor);
        CHECK(record.has_value());
        if (!record) return;
        CHECK(record->geometry_handles == std::vector<EntityId>{handles.geometry});
        CHECK(record->resource_ids == std::vector<std::uint64_t>{model_id});
        CHECK(cache.put(handles.actor, *record));
        evict_streaming_resources(*record, gpu_only);
        CHECK(resources.entry_info(model_id).has_value() == gpu_only);

        // Submit an affine edit while offline, then a partial edit during the
        // restore. Even a legacy cache record may not rewind either batch.
        TransformUpdateCommand edit{};
        edit.transform_handle = handles.transform;
        edit.fields = TransformField::Matrix;
        edit.matrix[1] = 0.5f + cycle;
        edit.position.x = edit.matrix[12] = 42.0f + cycle;
        hub.enqueue_transform_update(edit);
        CHECK(hub.apply_pending_transform_updates() == 1);
        edit.fields = TransformField::Scale;
        edit.scale.z = 2.0f;
        hub.enqueue_transform_update(edit);
        const auto preview = hub.transform_view(handles.transform);
        CHECK(preview && preview->position.x == 42.0f + cycle && preview->scale.z == 2.0f);
        CHECK(preview && preview->affine_basis[0][1] == 0.5f + cycle);
        hub.publish_transform_snapshot();
        CHECK(hub.apply_pending_transform_updates() == 1);
        const auto restored = cache.get(handles.actor);
        CHECK(restored.has_value());
        if (!restored) return;
        CHECK(restored->to_json().find("pos_x") == std::string::npos);
        CHECK(restored->to_json().find("affine_basis") == std::string::npos);
        restore_streaming_flags(handles.actor, *restored);
        if (!gpu_only) {
            CHECK(resources.add_resource(model_id, std::make_shared<Resource::IResource>("mesh"), 256));
        }

        // Older disk records may still contain the previous pose.
        auto json = restored->to_json();
        json.insert(1, R"("pos_x":-11,"scl_z":9,"affine_basis":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],)");
        const auto legacy = Cache::ActorStreamingRecord::from_json(json);
        CHECK(legacy && legacy->model_path == record->model_path);
        if (legacy) restore_streaming_flags(handles.actor, *legacy);
        CHECK(find_geometry(handles.geometry)->transform_handle == handles.transform);
        CHECK(Ecs::view<ModelTransform>().size() == count);
        const auto* live = find_transform(handles.transform);
        CHECK(live && live->position.x == 42.0f + cycle && live->scale.z == 2.0f);
        CHECK(live && live->affine_basis[0][1] == 0.5f + cycle);
        hub.publish_transform_snapshot();
        const auto committed = hub.transform_row(handles.transform);
        CHECK(committed && committed->position.x == 42.0f + cycle && committed->scale.z == 2.0f);
        CHECK(committed && committed->affine_basis[0][1] == 0.5f + cycle);
    }
    cache.remove(handles.actor);
    CHECK(resources.try_evict(model_id).success);
    for (auto id : {handles.actor, handles.profile, handles.optics, handles.acoustics,
                    handles.mechanics, handles.geometry, handles.transform, handles.model_resource}) {
        if (id) Ecs::destroy(id);
    }
}

}  // namespace

int main() {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("corona-streaming-" + std::to_string(
                         std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(dir)) return 1;
    {
        Corona::Cache::ActorCache cache(64 * 1024, 128 * 1024, dir);
        for (bool with_body : {false, true}) {
            for (bool gpu_only : {false, true}) round_trip(cache, with_body, gpu_only);
        }
    }
    std::filesystem::remove_all(dir);
    return failures == 0 ? 0 : 1;
}
