#include "ce_internal.h"

using namespace Corona::Sdk;

ce_status ce_scene_play_sound(ce_scene scene_handle, const ce_sound_desc* desc,
                              ce_sound* out_sound) {
    return CApi::guarded([&]() -> ce_status {
        if (desc == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "sound descriptor is required");
        }
        if (out_sound == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "sound output is required");
        }
        *out_sound = ce_sound{0};
        const ce_status header_status =
            CApi::check_header(&desc->header, sizeof(ce_sound_desc));
        if (header_status != CE_OK) return header_status;
        if (desc->path == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "sound path is required");
        }

        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;

        SoundDesc sound{};
        corona_sound_desc_default(&sound);
        sound.path = desc->path;
        sound.volume = desc->volume;
        sound.loop = desc->loop != 0;
        if (desc->source.bits != 0) {
            std::uint64_t sdk_actor = 0;
            if (!CApi::object_registry().find_actor(desc->source.bits, scene_handle.bits,
                                                    sdk_actor)) {
                return CApi::fail(CE_NOT_FOUND, "sound source actor was not found in this scene");
            }
            sound.source = ActorId{sdk_actor};
        }

        Result<SoundId> created = scene.play_sound(sound);
        if (!created) return CApi::fail_status(created.status(), "play_sound");
        const SoundId id = created.value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().add_sound(scene_handle.bits, id.bits);
        } catch (...) {
            (void)scene.stop_sound(id);
            return CApi::fail(CE_INTERNAL, "sound registry allocation failed");
        }
        out_sound->bits = handle;
        return CE_OK;
    });
}

ce_status ce_scene_stop_sound(ce_scene scene_handle, ce_sound sound_handle) {
    return CApi::guarded([&]() -> ce_status {
        if (sound_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "sound handle is invalid");
        }
        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;
        std::uint64_t sdk_sound = 0;
        if (!CApi::object_registry().find_sound(sound_handle.bits, scene_handle.bits,
                                                sdk_sound)) {
            return CApi::fail(CE_NOT_FOUND, "sound handle was not found in this scene");
        }
        const Status stopped = scene.stop_sound(SoundId{sdk_sound});
        if (stopped == Status::Ok || stopped == Status::StaleHandle ||
            stopped == Status::NotFound) {
            CApi::object_registry().remove_sound(sound_handle.bits);
        }
        return CApi::fail_status(stopped, "stop_sound");
    });
}

ce_status ce_scene_sound_count(ce_scene scene_handle, uint32_t* out_count) {
    return CApi::guarded([&]() -> ce_status {
        if (out_count == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "sound count output is required");
        }
        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;
        *out_count = scene.sound_count();
        return CE_OK;
    });
}
