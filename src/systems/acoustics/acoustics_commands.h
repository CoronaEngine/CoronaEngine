#pragma once

/// Acoustics 的跨线程交互边界（P3：写走命令，读走快照）。
///
/// 可写标量：volume / audio_enabled / resource_id；play()/stop() 也走这里的 FIFO 命令队列，
/// 不再使用事件总线。

#include <concurrency/dispatch.h>
#include <kernel/entity_id.h>
#include <kernel/core/runtime_context.h>
#include <kernel/state.h>
#include <core/shared_data_hub.h>
#include <ecs/access.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace Corona {

enum class AcousticsField : std::uint32_t {
    None = 0,
    Volume = 1u << 0,
    AudioEnabled = 1u << 1,
    ResourceId = 1u << 2,
};

constexpr AcousticsField operator|(AcousticsField lhs, AcousticsField rhs) {
    return static_cast<AcousticsField>(static_cast<std::uint32_t>(lhs) |
                                       static_cast<std::uint32_t>(rhs));
}

constexpr bool has_acoustics_field(AcousticsField fields, AcousticsField field) {
    return (static_cast<std::uint32_t>(fields) & static_cast<std::uint32_t>(field)) != 0;
}

struct AcousticsUpdateCommand {
    EntityId acoustics_handle{};
    AcousticsField fields{AcousticsField::None};
    float volume{1.0f};
    bool audio_enabled{true};
    std::uint64_t resource_id{0};
};

struct AcousticsUpdateKey {
    static std::uintptr_t get(const AcousticsUpdateCommand& command) noexcept {
        return command.acoustics_handle;
    }

    // Queue coalescing and read-your-writes use the same field mask.
    template <typename Target>
    static void project(Target& target, const AcousticsUpdateCommand& next) {
        if (has_acoustics_field(next.fields, AcousticsField::Volume)) target.volume = next.volume;
        if (has_acoustics_field(next.fields, AcousticsField::AudioEnabled)) target.audio_enabled = next.audio_enabled;
        if (has_acoustics_field(next.fields, AcousticsField::ResourceId)) target.resource_id = next.resource_id;
    }

    static void merge(AcousticsUpdateCommand& pending, const AcousticsUpdateCommand& next) noexcept {
        project(pending, next);
        pending.fields = pending.fields | next.fields;
    }
};

/// 请求播放一条音频（离散命令，按 playback_id 区分，不合并）。
struct AcousticsPlayCommand {
    std::uint64_t resource_id{0};
    bool loop{false};
    EntityId acoustics_handle{0};  ///< 非 0 为空间音频，0 为全局播放
    float volume{1.0f};
    std::uint64_t playback_id{0};  ///< 调用方分配的播放标识，停止时精确匹配
};

/// 请求停止一条音频（离散命令，按 playback_id 优先匹配）。
struct AcousticsStopCommand {
    std::uint64_t resource_id{0};
    EntityId acoustics_handle{0};  ///< 非 0 时按声学组件停止空间播放
    std::uint64_t playback_id{0};  ///< 非 0 时优先按播放标识停止
};

struct AcousticsSnapshotRow {
    EntityId handle{0};
    float volume{1.0f};
    bool audio_enabled{true};
    std::uint64_t resource_id{0};
};

struct AcousticsSnapshot {
    std::uint64_t tick{0};
    std::vector<AcousticsSnapshotRow> rows;
};

class AcousticsCommandChannel
    : public Kernel::State::Channel<AcousticsSnapshot, AcousticsUpdateCommand, AcousticsUpdateKey> {
   public:
    using Playback = std::variant<AcousticsPlayCommand, AcousticsStopCommand>;
    using PlaybackBuffer = Dispatch::Queue<Playback>;

    static AcousticsCommandChannel& instance() {
        if (auto* owned = RuntimeContext::find<AcousticsCommandChannel>()) return *owned;
        static AcousticsCommandChannel legacy;
        return legacy;
    }

    // Keep the device patch and playback in the same consumer tick. A full
    // playback queue must leave the pending device view untouched.
    [[nodiscard]] bool submit(Playback playback) {
        std::lock_guard lock(playback_mutex_);
        if (!Dispatch::post(playback_, playback)) return false;
        AcousticsUpdateCommand patch{};
        if (const auto* play = std::get_if<AcousticsPlayCommand>(&playback)) {
            patch.acoustics_handle = play->acoustics_handle;
            patch.fields = AcousticsField::Volume | AcousticsField::ResourceId |
                           AcousticsField::AudioEnabled;
            patch.volume = play->volume;
            patch.resource_id = play->resource_id;
            patch.audio_enabled = true;
        } else {
            patch.acoustics_handle = std::get<AcousticsStopCommand>(playback).acoustics_handle;
            patch.fields = AcousticsField::ResourceId;
            patch.resource_id = 0;
        }
        if (patch.acoustics_handle != 0) write(patch);
        return true;
    }

    struct Pending {
        std::span<const AcousticsUpdateCommand> updates;
        std::vector<Playback> playback;
    };

    [[nodiscard]] Pending drain() {
        std::lock_guard lock(playback_mutex_);
        return {begin_apply(), playback_.drain()};
    }

   private:
    std::mutex playback_mutex_;
    PlaybackBuffer playback_;
};

inline AcousticsSnapshotRow make_acoustics_row(EntityId handle, const AcousticsDevice& device) {
    AcousticsSnapshotRow row;
    row.handle = handle;
    row.volume = device.volume;
    row.audio_enabled = device.audio_enabled;
    row.resource_id = device.resource_id;
    return row;
}

/// 拥有者线程：从槽位重建整份快照
inline void publish_acoustics_snapshot() {
    AcousticsCommandChannel::instance().finish_apply();
    AcousticsSnapshot snapshot;
    snapshot.tick = AcousticsCommandChannel::instance().snapshots().revision() + 1;
    for (const auto entity : Corona::Ecs::view<AcousticsDevice>()) {
        const auto handle = Corona::Ecs::to_handle(entity);
        const auto& device = Corona::Ecs::get<AcousticsDevice>(handle);
        if (handle == 0) {
            continue;
        }
        snapshot.rows.push_back(make_acoustics_row(handle, device));
    }
    AcousticsCommandChannel::instance().publish(std::move(snapshot));
}

[[nodiscard]] inline std::optional<AcousticsSnapshotRow> acoustics_row(EntityId handle) {
    return AcousticsCommandChannel::instance().published(handle);
}

/// 已发布快照叠加正在应用、尚未入帧的属性修改。
[[nodiscard]] inline std::optional<AcousticsSnapshotRow> acoustics_view(EntityId handle) {
    return AcousticsCommandChannel::instance().read(handle);
}

}  // namespace Corona
