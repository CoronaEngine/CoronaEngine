#include <corona/events/acoustics_system_events.h>
#include <corona/kernel/core/kernel_context.h>
#include <corona/kernel/event/i_event_bus.h>
#include <corona/sdk/scene.h>

#include "scene_state.h"

namespace Corona::Sdk {

namespace {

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

Corona::API::EnvironmentProperties to_api_environment(const EnvironmentDesc& desc) {
    Corona::API::EnvironmentProperties properties;
    properties.sun_direction =
        std::array<float, 3>{desc.sun_direction.x, desc.sun_direction.y, desc.sun_direction.z};
    properties.sun_intensity = desc.sun_intensity;
    properties.sky_intensity = desc.sky_intensity;
    properties.gravity =
        std::array<float, 3>{desc.gravity.x, desc.gravity.y, desc.gravity.z};
    properties.floor_y = desc.floor_y;
    properties.floor_restitution = desc.floor_restitution;
    properties.fixed_dt = desc.fixed_dt;
    return properties;
}

EnvironmentState from_api_environment(const Corona::API::EnvironmentState& state) {
    EnvironmentState result;
    result.sun_direction =
        ktm::fvec3{state.sun_direction[0], state.sun_direction[1], state.sun_direction[2]};
    result.sun_intensity = state.sun_intensity;
    result.sky_intensity = state.sky_intensity;
    result.gravity = ktm::fvec3{state.gravity[0], state.gravity[1], state.gravity[2]};
    result.floor_y = state.floor_y;
    result.floor_restitution = state.floor_restitution;
    result.fixed_dt = state.fixed_dt;
    return result;
}

}  // namespace

Status Scene::set_environment(const EnvironmentDesc& environment) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    if (!impl_->environment) {
        impl_->environment = std::make_unique<Corona::API::Environment>();
        if (!impl_->environment->is_valid()) {
            impl_->environment.reset();
            return Status::Internal;
        }
        impl_->scene->set_environment(impl_->environment.get());
    }
    impl_->environment->set_properties(to_api_environment(environment));
    ++impl_->revision;
    return Status::Ok;
}

EnvironmentState Scene::environment() const {
    if (!impl_ || !impl_->alive || !impl_->environment) return EnvironmentState{};
    return from_api_environment(impl_->environment->get_state());
}

Result<SoundId> Scene::play_sound(const SoundDesc& sound) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    if (sound.path.empty()) return Status::InvalidArgument;

    auto imported = Corona::API::import_media(sound.path);
    if (imported.resource_id == 0) return Status::IoError;

    auto* event_bus = Corona::Kernel::KernelContext::instance().event_bus();
    if (event_bus == nullptr) return Status::ShuttingDown;
    // acoustics_handle 0 is the non-spatial path: the sound has no position in the scene.
    event_bus->publish<Corona::Events::PlayAudioEvent>({imported.resource_id, sound.loop, 0});

    auto record = std::make_unique<detail::SoundRecord>();
    record->resource_id = imported.resource_id;
    record->volume = sound.volume;
    record->alive = true;
    impl_->sounds.push_back(std::move(record));
    ++impl_->revision;

    const std::uint64_t index = impl_->sounds.size();
    return SoundId{make_handle(static_cast<std::uint32_t>(index),
                               impl_->sounds.back()->generation)};
}

Status Scene::stop_sound(SoundId sound) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    auto* record = live_sound(*impl_, sound);
    if (record == nullptr) return Status::NotFound;

    if (auto* event_bus = Corona::Kernel::KernelContext::instance().event_bus()) {
        event_bus->publish<Corona::Events::StopAudioEvent>({record->resource_id, 0});
    }
    record->alive = false;
    ++record->generation;
    ++impl_->revision;
    return Status::Ok;
}

Status Scene::set_sound_volume(SoundId sound, float volume) {
    if (!impl_ || !impl_->alive) return Status::ShuttingDown;
    auto* record = live_sound(*impl_, sound);
    if (record == nullptr) return Status::NotFound;
    if (volume < 0.0f) return Status::InvalidArgument;
    // The engine's non-spatial playback path does not take a per-sound volume yet.
    record->volume = volume;
    return Status::Unsupported;
}

std::uint32_t Scene::sound_count() const {
    if (!impl_ || !impl_->alive) return 0;
    std::uint32_t count = 0;
    for (const auto& record : impl_->sounds) {
        if (record && record->alive) ++count;
    }
    return count;
}

}  // namespace Corona::Sdk
