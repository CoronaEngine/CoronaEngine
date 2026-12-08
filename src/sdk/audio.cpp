#include <corona/events/acoustics_system_events.h>
#include <corona/kernel/core/kernel_context.h>
#include <corona/kernel/event/i_event_bus.h>
#include <corona/ecs/structural_commands.h>
#include <corona/resource/resource_manager.h>
#include <corona/resource/types/audio.h>
#include <corona/sdk/scene.h>
#include <corona/shared_data_hub.h>
#include <corona/systems/acoustics/acoustics_commands.h>
#include <corona/systems/geometry/scene_commands.h>
#include <corona/systems/optics/environment_commands.h>
#include <corona/utils/path_utils.h>

#include <algorithm>
#include <utility>
#include <vector>
#include <mutex>

#include "scene_state.h"

namespace Corona::Sdk {

namespace {

/// Short, never held across a call that waits for the DAG boundary.
using SceneGuard = std::lock_guard<std::recursive_mutex>;

detail::SoundRecord* live_sound(detail::SceneState& state, SoundId id) {
    if (id.bits == 0) return nullptr;
    const auto index = static_cast<std::uint32_t>(id.bits & 0xffffffffu);
    const auto generation = static_cast<std::uint32_t>(id.bits >> 32);
    if (index == 0 || index > state.sounds.size()) return nullptr;
    auto& record = state.sounds[index - 1];
    if (!record || !record->alive) return nullptr;
    if (record->generation != generation) return nullptr;
    return record.get();
}

/// 与 scene.cpp 的 live_record 同一规则：按 index+generation 判定代理是否仍有效。
detail::ActorRecord* live_actor(detail::SceneState& state, ActorId id) {
    if (!is_valid(id)) return nullptr;
    const std::uint32_t index = handle_index(id);
    if (index == 0 || index > state.actors.size()) return nullptr;
    auto& record = state.actors[index - 1];
    if (!record || !record->alive) return nullptr;
    if (record->generation != handle_generation(id)) return nullptr;
    return record.get();
}

Corona::EnvironmentUpdateCommand environment_command(std::uintptr_t environment_handle,
                                                     const EnvironmentDesc& desc) {
    Corona::EnvironmentUpdateCommand command{};
    command.environment_handle = environment_handle;
    command.fields = Corona::EnvironmentField::SunDirection |
                     Corona::EnvironmentField::SunIntensity |
                     Corona::EnvironmentField::SkyIntensity |
                     Corona::EnvironmentField::Gravity |
                     Corona::EnvironmentField::FloorY |
                     Corona::EnvironmentField::FloorRestitution |
                     Corona::EnvironmentField::FixedDt;
    command.sun_direction = ktm::fvec3{desc.sun_direction.x, desc.sun_direction.y,
                                       desc.sun_direction.z};
    command.sun_intensity = desc.sun_intensity;
    command.sky_intensity = desc.sky_intensity;
    command.gravity = ktm::fvec3{desc.gravity.x, desc.gravity.y, desc.gravity.z};
    command.floor_y = desc.floor_y;
    command.floor_restitution = desc.floor_restitution;
    command.fixed_dt = desc.fixed_dt;
    return command;
}

/// Import through the resource manager and keep only audio. Both spatial and non-spatial
/// playback use the decoded PCM; a video resource is not something play_sound can use.
std::uint64_t import_audio(const std::string& path) {
    auto& manager = Corona::Resource::ResourceManager::get_instance();
    const auto id = manager.import_sync(Corona::Utils::utf8_to_path(path));
    if (id == Corona::Resource::IResource::INVALID_UID) return 0;

    // acquire_read<T> is an unchecked cast; take the base and probe the concrete type.
    auto handle = manager.acquire_read<Corona::Resource::IResource>(id);
    if (!handle) return 0;
    if (dynamic_cast<const Corona::Resource::Audio*>(&*handle) == nullptr) return 0;
    return id;
}

}  // namespace

Status Scene::set_environment(const EnvironmentDesc& environment) {
    if (!impl_) return Status::ShuttingDown;

    std::uintptr_t environment_handle = 0;
    {
        SceneGuard lock(impl_->mutex);
        if (!impl_->alive) return Status::ShuttingDown;
        environment_handle = impl_->environment_handle;
    }

    // Creating the environment entity waits for a DAG boundary: never hold the scene lock for it.
    if (environment_handle == 0) {
        Corona::Ecs::CreateEnvironmentPayload payload{};
        payload.environment.sun_position = ktm::fvec3{1.0f, 1.0f, 1.0f};
        environment_handle = Corona::Ecs::request_create_environment(std::move(payload));
        if (environment_handle == 0) return Status::Internal;
    }

    SceneGuard lock(impl_->mutex);
    if (!impl_->alive) return Status::ShuttingDown;
    if (impl_->environment_handle == 0) {
        impl_->environment_handle = environment_handle;
        Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::SetEnvironment,
                                   environment_handle);
    } else if (impl_->environment_handle != environment_handle) {
        // Another thread created the scene's environment first; drop the loser instead of
        // leaving an orphan.
        (void)Corona::Ecs::request_destroy_entity(environment_handle, "duplicate_environment");
        environment_handle = impl_->environment_handle;
    }

    Corona::EnvironmentCommandChannel::instance().commands().push(
        environment_command(environment_handle, environment));
    ++impl_->revision;
    return Status::Ok;
}

EnvironmentState Scene::environment() const {
    if (!impl_) return EnvironmentState{};
    std::uintptr_t environment_handle = 0;
    {
        SceneGuard lock(impl_->mutex);
        if (!impl_->alive) return EnvironmentState{};
        environment_handle = impl_->environment_handle;
    }
    if (environment_handle == 0) return EnvironmentState{};

    const auto view = Corona::environment_view(environment_handle)
                          .value_or(Corona::EnvironmentSnapshotRow{});
    EnvironmentState result;
    result.sun_direction = view.sun_direction;
    result.sun_intensity = view.sun_intensity;
    result.sky_intensity = view.sky_intensity;
    result.gravity = view.gravity;
    result.floor_y = view.floor_y;
    result.floor_restitution = view.floor_restitution;
    result.fixed_dt = view.fixed_dt;
    return result;
}

Result<SoundId> Scene::play_sound(const SoundDesc& sound) {
    if (!impl_) return Status::ShuttingDown;
    if (sound.path.empty()) return Status::InvalidArgument;

    // A spatial sound binds to the actor's acoustics device. Resolve the source before the
    // import so a dead actor fails without touching the resource cache.
    std::uintptr_t acoustics_handle = 0;
    {
        SceneGuard lock(impl_->mutex);
        if (!impl_->alive) return Status::ShuttingDown;
        if (is_valid(sound.source)) {
            auto* actor = live_actor(*impl_, sound.source);
            if (actor == nullptr) return Status::NotFound;
            acoustics_handle = actor->acoustics_handle;
            if (acoustics_handle == 0) return Status::Unsupported;
        }
    }

    // Importing may take a while; the scene lock stays out of it.
    const auto resource_id = import_audio(sound.path);
    if (resource_id == 0) return Status::IoError;

    auto* event_bus = Corona::Kernel::KernelContext::instance().event_bus();
    if (event_bus == nullptr) return Status::ShuttingDown;

    const float volume = std::max(0.0f, sound.volume);

    auto record = std::make_unique<detail::SoundRecord>();
    record->resource_id = resource_id;
    record->volume = volume;
    record->acoustics_handle = acoustics_handle;
    record->alive = true;

    std::uint64_t sound_bits = 0;
    {
        SceneGuard lock(impl_->mutex);
        if (!impl_->alive) return Status::ShuttingDown;
        const std::uint64_t index = impl_->sounds.size() + 1;
        const std::uint32_t generation = record->generation;
        sound_bits = make_handle(static_cast<std::uint32_t>(index), generation);
        impl_->sounds.push_back(std::move(record));
        ++impl_->revision;
    }

    // Spatial: seed the actor's audio device before the event is processed. The acoustics update
    // runs before playback requests in the same tick, so the first frame already has the right
    // resource/volume.
    if (acoustics_handle != 0) {
        Corona::AcousticsUpdateCommand command{};
        command.acoustics_handle = acoustics_handle;
        command.fields = Corona::AcousticsField::Volume | Corona::AcousticsField::ResourceId |
                         Corona::AcousticsField::AudioEnabled;
        command.volume = volume;
        command.resource_id = resource_id;
        command.audio_enabled = true;
        Corona::AcousticsCommandChannel::instance().commands().push(command);
    }

    // Publish after the record exists: a scene that died in between must not start a playback
    // nothing tracks. `sound_bits` is also the playback id used by stop.
    // acoustics_handle 0 is the non-spatial path: the sound has no position in the scene.
    event_bus->publish<Corona::Events::PlayAudioEvent>(
        {resource_id, sound.loop, acoustics_handle, volume, sound_bits});

    return SoundId{sound_bits};
}

Status Scene::stop_sound(SoundId sound) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_->mutex);
    if (!impl_->alive) return Status::ShuttingDown;
    auto* record = live_sound(*impl_, sound);
    if (record == nullptr) return Status::NotFound;

    if (auto* event_bus = Corona::Kernel::KernelContext::instance().event_bus()) {
        event_bus->publish<Corona::Events::StopAudioEvent>(
            {record->resource_id, record->acoustics_handle, sound.bits});
    }
    if (record->acoustics_handle != 0) {
        // Release the actor's audio device; a later play on the same actor re-seeds it.
        Corona::AcousticsUpdateCommand command{};
        command.acoustics_handle = record->acoustics_handle;
        command.fields = Corona::AcousticsField::ResourceId;
        command.resource_id = 0;
        Corona::AcousticsCommandChannel::instance().commands().push(command);
    }
    record->alive = false;
    ++record->generation;
    ++impl_->revision;
    return Status::Ok;
}


std::uint32_t Scene::sound_count() const {
    if (!impl_) return 0;
    SceneGuard lock(impl_->mutex);
    if (!impl_->alive) return 0;
    std::uint32_t count = 0;
    for (const auto& record : impl_->sounds) {
        if (record && record->alive) ++count;
    }
    return count;
}

}  // namespace Corona::Sdk