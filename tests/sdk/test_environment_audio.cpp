#include <CoronaEngine.h>
#include <kernel/execution/read_scope.h>
#include <future>
#include <ecs/structural_commands.h>
#include <atomic>
#include <chrono>
#include <semaphore>
#include <systems/acoustics/acoustics_commands.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

std::atomic<bool> pause_requested{false};
std::binary_semaphore paused{0}, resume_owner{0};

void pause_audio_consumer() {
    if (!pause_requested.exchange(false)) return;
    paused.release();
    (void)resume_owner.try_acquire_for(std::chrono::seconds(10));
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

/// Minimal 16-bit mono PCM WAV so the test does not depend on an audio asset in the repo.
std::filesystem::path write_wav_fixture() {
    const auto directory = std::filesystem::current_path() / "sdk-audio-test-assets";
    std::filesystem::create_directories(directory);
    const auto path = directory / "tone.wav";

    constexpr std::uint32_t sample_rate = 22050;
    constexpr std::uint16_t channels = 1;
    constexpr std::uint16_t bits_per_sample = 16;
    constexpr std::uint32_t frames = 441;  // 20 ms
    std::vector<std::int16_t> samples(frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double phase = 2.0 * 3.141592653589793 * 440.0 * i / sample_rate;
        samples[i] = static_cast<std::int16_t>(std::sin(phase) * 8000.0);
    }

    std::ofstream out(path, std::ios::binary);
    const auto u16 = [&out](std::uint16_t value) {
        out.write(reinterpret_cast<const char*>(&value), sizeof(value));
    };
    const auto u32 = [&out](std::uint32_t value) {
        out.write(reinterpret_cast<const char*>(&value), sizeof(value));
    };
    const std::uint32_t data_bytes = frames * channels * (bits_per_sample / 8);
    out.write("RIFF", 4);
    u32(36 + data_bytes);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    u32(16);
    u16(1);  // PCM
    u16(channels);
    u32(sample_rate);
    u32(sample_rate * channels * (bits_per_sample / 8));
    u16(channels * (bits_per_sample / 8));
    u16(bits_per_sample);
    out.write("data", 4);
    u32(data_bytes);
    out.write(reinterpret_cast<const char*>(samples.data()), data_bytes);
    return path;
}

}  // namespace

int main() {
    using namespace Corona::Sdk;

    {
        Corona::AcousticsCommandChannel channel;
        using Play = Corona::AcousticsPlayCommand;
        using Stop = Corona::AcousticsStopCommand;
        CHECK(channel.submit(Play{10, false, 7, 1.0f, 1}));
        CHECK(channel.submit(Stop{10, 7, 1}));
        CHECK(channel.submit(Play{11, false, 7, 0.5f, 2}));
        for (std::size_t i = 3; i < Corona::AcousticsCommandChannel::PlaybackBuffer::kDefaultCapacity; ++i) {
            CHECK(channel.submit(Stop{}));
        }
        CHECK(!channel.submit(Stop{11, 7, 2}));
        CHECK(!channel.submit(Play{12, false, 7, 0.1f, 3}));
        const auto pending = channel.drain();
        CHECK(pending.updates.size() == 1 && pending.updates[0].resource_id == 11);
        CHECK(pending.playback.size() >= 3 &&
              std::holds_alternative<Play>(pending.playback[0]) &&
              std::holds_alternative<Stop>(pending.playback[1]) &&
              std::holds_alternative<Play>(pending.playback[2]));
        CHECK(channel.submit(Stop{11, 7, 2}));
    }

    const Status engine_status = Engine::instance().initialize();
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    auto scene_result = engine.create_scene();
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    // ---- environment -----------------------------------------------------------------
    EnvironmentDesc env{};
    corona_environment_desc_default(&env);
    env.sun_intensity = 3.5f;
    env.gravity = ktm::fvec3{0.0f, -3.0f, 0.0f};
    env.floor_y = -1.0f;

    CHECK(scene.set_environment(env) == Status::Ok);
    engine.tick(0.0);
    engine.tick(0.0);

    const auto read_back = scene.environment();
    CHECK(near(read_back.sun_intensity, 3.5f));
    CHECK(near(read_back.gravity.y, -3.0f));
    CHECK(near(read_back.floor_y, -1.0f));
    {
        Corona::Kernel::State::ReadScope read;
        CHECK(near(scene.environment().sun_intensity, 3.5f));
        auto update = env;
        update.sun_intensity = 8.0f;
        auto writer = std::async(std::launch::async, [&] { return scene.set_environment(update); });
        CHECK(writer.get() == Status::Ok);
        CHECK(near(scene.environment().sun_intensity, 3.5f));
        CHECK(!read.valid());
    }
    CHECK(near(scene.environment().sun_intensity, 8.0f));

    // ---- audio: a missing file fails without minting a handle -------------------------
    SoundDesc missing{};
    corona_sound_desc_default(&missing);
    missing.path = "definitely-not-audio.wav";
    CHECK(!static_cast<bool>(scene.play_sound(missing)));
    CHECK(scene.sound_count() == 0);

    // ---- audio: non-spatial instances are independent, stop is per playback ----------
    const auto wav = write_wav_fixture();
    SoundDesc tone{};
    corona_sound_desc_default(&tone);
    tone.path = wav.string();
    tone.volume = 0.5f;

    auto first = scene.play_sound(tone);
    CHECK(static_cast<bool>(first));
    auto second = scene.play_sound(tone);
    CHECK(static_cast<bool>(second));
    engine.tick(0.0);
    engine.tick(0.0);
    CHECK(scene.sound_count() == 2);

    // A rejected play must not mint an ID. A rejected stop must be retryable.
    CHECK(Corona::Ecs::add_tick_boundary_task(pause_audio_consumer));
    pause_requested = true;
    const bool held = paused.try_acquire_for(std::chrono::seconds(5));
    CHECK(held);
    if (held) {
        auto& channel = Corona::AcousticsCommandChannel::instance();
        for (std::size_t i = 0; i < Corona::AcousticsCommandChannel::PlaybackBuffer::kDefaultCapacity; ++i) {
            if (!channel.submit(Corona::AcousticsStopCommand{})) break;
        }
        const auto revision = scene.revision();
        CHECK(scene.play_sound(tone).status() == Status::NotReady);
        if (first) CHECK(scene.stop_sound(first.value()) == Status::NotReady);
        CHECK(scene.sound_count() == 2 && scene.revision() == revision);
    }
    resume_owner.release();
    engine.tick(0.0);
    engine.tick(0.0);

    if (first && second) {
        CHECK(scene.stop_sound(first.value()) == Status::Ok);
        CHECK(scene.sound_count() == 1);
        CHECK(scene.stop_sound(second.value()) == Status::Ok);
        CHECK(scene.sound_count() == 0);
    }

    // ---- audio: an actor-sourced sound is spatial and dies with the actor ------------
    ActorDesc actor_desc{};
    corona_actor_desc_default(&actor_desc);
    actor_desc.name = "speaker";
    auto actor_result = scene.create_actor(actor_desc);
    CHECK(static_cast<bool>(actor_result));
    if (actor_result) {
        Actor speaker = std::move(actor_result).value();

        SoundDesc spatial = tone;
        spatial.source = speaker.id();
        auto spatial_sound = scene.play_sound(spatial);
        CHECK(static_cast<bool>(spatial_sound));
        engine.tick(0.0);
        engine.tick(0.0);
        CHECK(scene.sound_count() == 1);
        if (spatial_sound) {
            CHECK(scene.stop_sound(spatial_sound.value()) == Status::Ok);
        }
        CHECK(scene.sound_count() == 0);

        CHECK(scene.destroy_actor(std::move(speaker)) == Status::Ok);
        engine.tick(0.0);
        engine.tick(0.0);
        // A stale actor id must not start playback.
        CHECK(!static_cast<bool>(scene.play_sound(spatial)));
    }

    if (g_failures == 0) std::printf("SdkEnvironmentAudioTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
