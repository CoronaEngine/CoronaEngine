// A consumer that has the SDK headers and ktm, and nothing else. Compiling this proves the
// public surface does not need an engine header, a third-party type or a source-tree path.
#include <corona/sdk/corona_sdk.h>

int main() {
    using namespace Corona::Sdk;

    EngineDesc engine{};
    engine.systems = kSystemsScene;
    engine.tick_rate = 60;
    engine.working_directory = "content";

    SceneDesc scene{};
    scene.name = "consumer";

    ActorDesc actor{};
    actor.name = "cube";
    actor.transform.position = ktm::fvec3{1.0f, 2.0f, 3.0f};
    actor.transform.rotation.yaw = 0.5f;

    MaterialOverride paint;
    paint.name = "Body";
    paint.metallic = 0.8f;
    actor.materials.push_back(paint);

    CameraDesc camera{};
    camera.projection.near_plane = 0.2f;

    EnvironmentDesc environment{};
    environment.sun_intensity = 2.0f;

    SoundDesc sound{};
    sound.path = "music.ogg";

    // Consume the values so nothing is optimised away before the compiler checks the headers.
    return engine.systems == 0 || scene.name.empty() || actor.materials.empty() ||
                   camera.projection.near_plane <= 0.0f || environment.sun_intensity <= 0.0f ||
                   sound.path.empty()
               ? 1
               : 0;
}
