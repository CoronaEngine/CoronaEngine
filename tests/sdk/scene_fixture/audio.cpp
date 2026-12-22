#include "internal.h"

using namespace Corona::Sdk;

abi_status scene_play_sound(scene_handle scene_id, const sound_desc* desc,
                              sound_handle* out_sound) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "sound descriptor is required");
        }
        if (out_sound == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "sound output is required");
        }
        *out_sound = sound_handle{0};
        const abi_status header_status =
            CApi::check_header(&desc->header, sizeof(sound_desc));
        if (header_status != ABI_OK) return header_status;
        if (desc->path == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "sound path is required");
        }

        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;

        SoundDesc sound{};
        corona_sound_desc_default(&sound);
        sound.path = desc->path;
        sound.volume = desc->volume;
        sound.loop = desc->loop != 0;
        if (desc->source.bits != 0) {
            std::uint64_t sdk_actor = 0;
            if (!CApi::object_registry().find_actor(desc->source.bits, scene_id.bits,
                                                    sdk_actor)) {
                return CApi::fail(ABI_NOT_FOUND, "sound source actor was not found in this scene");
            }
            sound.source = ActorId{sdk_actor};
        }

        Result<SoundId> created = scene.play_sound(sound);
        if (!created) return CApi::fail_status(created.status(), "play_sound");
        const SoundId id = created.value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().add_sound(scene_id.bits, id.bits);
        } catch (...) {
            (void)scene.stop_sound(id);
            return CApi::fail(ABI_INTERNAL, "sound registry allocation failed");
        }
        out_sound->bits = handle;
        return ABI_OK;
    });
}

abi_status scene_stop_sound(scene_handle scene_id, sound_handle sound_id) {
    return CApi::guarded([&]() -> abi_status {
        if (sound_id.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "sound handle is invalid");
        }
        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;
        std::uint64_t sdk_sound = 0;
        if (!CApi::object_registry().find_sound(sound_id.bits, scene_id.bits,
                                                sdk_sound)) {
            return CApi::fail(ABI_NOT_FOUND, "sound handle was not found in this scene");
        }
        const Status stopped = scene.stop_sound(SoundId{sdk_sound});
        if (stopped == Status::Ok || stopped == Status::StaleHandle ||
            stopped == Status::NotFound) {
            CApi::object_registry().remove_sound(sound_id.bits);
        }
        return CApi::fail_status(stopped, "stop_sound");
    });
}

abi_status scene_sound_count(scene_handle scene_id, uint32_t* out_count) {
    return CApi::guarded([&]() -> abi_status {
        if (out_count == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "sound count output is required");
        }
        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;
        *out_count = scene.sound_count();
        return ABI_OK;
    });
}
