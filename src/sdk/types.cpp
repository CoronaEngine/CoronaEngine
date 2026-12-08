#include <corona/sdk/corona_sdk.h>

namespace Corona::Sdk {

// The desc helpers stamp only the size/version header. The structs carry their own member
// initialisers, so a value-initialised desc is already complete; wiping the whole struct here
// silently discarded any field a caller had set before calling (a model path, for example).
// C callers must zero-initialise the struct first, since C has no member initialisers.

const char* to_string(Status status) noexcept {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::InvalidArgument: return "InvalidArgument";
        case Status::WrongThread: return "WrongThread";
        case Status::StaleHandle: return "StaleHandle";
        case Status::NotFound: return "NotFound";
        case Status::Unsupported: return "Unsupported";
        case Status::IoError: return "IoError";
        case Status::OutOfMemory: return "OutOfMemory";
        case Status::ShuttingDown: return "ShuttingDown";
        case Status::Internal: return "Internal";
        case Status::NotReady: return "NotReady";
    }
    return "Internal";
}

void corona_engine_desc_default(EngineDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(EngineDesc)), kStructVersion};
}

void corona_scene_desc_default(SceneDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(SceneDesc)), kStructVersion};
}

void corona_actor_desc_default(ActorDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(ActorDesc)), kStructVersion};
}

void corona_geometry_desc_default(GeometryDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(GeometryDesc)), kStructVersion};
}

void corona_mechanics_desc_default(MechanicsDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(MechanicsDesc)), kStructVersion};
}

void corona_camera_desc_default(CameraDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(CameraDesc)), kStructVersion};
}

void corona_environment_desc_default(EnvironmentDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(EnvironmentDesc)), kStructVersion};
}

void corona_sound_desc_default(SoundDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(SoundDesc)), kStructVersion};
}

void corona_screenshot_desc_default(ScreenshotDesc* desc) noexcept {
    if (desc == nullptr) return;
    desc->header = CoronaHeader{static_cast<std::uint32_t>(sizeof(ScreenshotDesc)), kStructVersion};
}

}  // namespace Corona::Sdk