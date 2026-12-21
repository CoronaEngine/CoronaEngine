#pragma once

/// Acoustics 的跨线程交互边界（P3：写走命令，读走快照）。
///
/// 可写标量：volume / audio_enabled / resource_id；play()/stop() 也走这里的 FIFO 命令队列，
/// 不再使用事件总线。

#include <kernel/command/command_buffer.h>
#include <kernel/core/runtime_context.h>
#include <kernel/command/snapshot_channel.h>
#include <kernel/core/runtime_context.h>
#include <core/shared_data_hub.h>
#include <kernel/core/runtime_context.h>
#include <ecs/access.h>
#include <kernel/core/runtime_context.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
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

    static void merge(AcousticsUpdateCommand& pending, const AcousticsUpdateCommand& next) noexcept {
        if (has_acoustics_field(next.fields, AcousticsField::Volume)) pending.volume = next.volume;
        if (has_acoustics_field(next.fields, AcousticsField::AudioEnabled)) pending.audio_enabled = next.audio_enabled;
        if (has_acoustics_field(next.fields, AcousticsField::ResourceId)) pending.resource_id = next.resource_id;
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

    static std::uintptr_t get(const AcousticsPlayCommand& command) noexcept {
        return static_cast<std::uintptr_t>(command.playback_id);
    }
};

/// 请求停止一条音频（离散命令，按 playback_id 优先匹配）。
struct AcousticsStopCommand {
    std::uint64_t resource_id{0};
    EntityId acoustics_handle{0};  ///< 非 0 时按声学组件停止空间播放
    std::uint64_t playback_id{0};  ///< 非 0 时优先按播放标识停止

    static std::uintptr_t get(const AcousticsStopCommand& command) noexcept {
        return static_cast<std::uintptr_t>(command.playback_id);
    }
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

class AcousticsCommandChannel {
   public:
    using Buffer = Kernel::CommandBuffer<AcousticsUpdateCommand, AcousticsUpdateKey,
                                         Kernel::CoalescePolicy::LatestWins>;
    using PlayBuffer = Kernel::CommandBuffer<AcousticsPlayCommand, AcousticsPlayCommand,
                                             Kernel::CoalescePolicy::Fifo>;
    using StopBuffer = Kernel::CommandBuffer<AcousticsStopCommand, AcousticsStopCommand,
                                             Kernel::CoalescePolicy::Fifo>;

    static AcousticsCommandChannel& instance() {
        if (auto* owned = RuntimeContext::find<AcousticsCommandChannel>()) return *owned;
        static AcousticsCommandChannel legacy;
        return legacy;
    }

    [[nodiscard]] Buffer& commands() { return commands_; }
    [[nodiscard]] PlayBuffer& plays() { return plays_; }
    [[nodiscard]] StopBuffer& stops() { return stops_; }
    [[nodiscard]] Kernel::SnapshotChannel<AcousticsSnapshot>& snapshots() { return snapshots_; }

   private:
    Buffer commands_;
    PlayBuffer plays_;
    StopBuffer stops_;
    Kernel::SnapshotChannel<AcousticsSnapshot> snapshots_;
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
    AcousticsCommandChannel::instance().snapshots().publish(std::move(snapshot));
}

[[nodiscard]] inline std::optional<AcousticsSnapshotRow> acoustics_row(EntityId handle) {
    if (handle == 0) {
        return std::nullopt;
    }
    auto snapshot = AcousticsCommandChannel::instance().snapshots().read();
    if (!snapshot) {
        return std::nullopt;
    }
    for (const auto& row : snapshot->rows) {
        if (row.handle == handle) {
            return row;
        }
    }
    return std::nullopt;
}

/// 有效值 = 快照（已提交）+ 待处理命令（pending）。
/// 没有快照但有 pending 时也要能读出来 —— 例如"刚绑定资源就 play()"。
[[nodiscard]] inline std::optional<AcousticsSnapshotRow> acoustics_view(EntityId handle) {
    if (handle == 0) {
        return std::nullopt;
    }
    std::optional<AcousticsSnapshotRow> view = acoustics_row(handle);
    if (const auto pending = AcousticsCommandChannel::instance().commands().peek(handle)) {
        if (!view.has_value()) {
            view.emplace();
            view->handle = handle;
        }
        if (has_acoustics_field(pending->fields, AcousticsField::Volume)) {
            view->volume = pending->volume;
        }
        if (has_acoustics_field(pending->fields, AcousticsField::AudioEnabled)) {
            view->audio_enabled = pending->audio_enabled;
        }
        if (has_acoustics_field(pending->fields, AcousticsField::ResourceId)) {
            view->resource_id = pending->resource_id;
        }
    }
    return view;
}

}  // namespace Corona
