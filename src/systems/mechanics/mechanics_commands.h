#pragma once

/// Mechanics 的跨线程交互边界（P3：写走命令，读走快照）。
///
/// 与相机/变换不同，这一层**不放进 SharedDataHub**：`shared_data_hub.h` 被全仓
/// 广泛包含，任何新增命令类型都会让所有 TU 重新编译。把每个领域的入站通道放在
/// 它自己的头里，blast radius 就只有"拥有者系统 + 生产方"这几个 TU。
/// 这也是后续 Optics/Acoustics/Environment 批次化时要沿用的形状。
///
/// 用法：
/// @code
///   // 生产方（CEF / 脚本 / EngineAPI）
///   MechanicsUpdateCommand cmd{};
///   cmd.mechanics_handle = handle;
///   cmd.fields = MechanicsField::Mass;
///   cmd.mass = 2.5f;
///   MechanicsCommandChannel::instance().push(cmd);
///
///   // 拥有者（MechanicsSystem::update 开头）
///   apply_pending_mechanics_updates();
///
///   // 读者（任意线程）
///   if (auto view = mechanics_view(handle)) { view->mass ... }
/// @endcode

#include <kernel/core/runtime_context.h>
#include <kernel/execution/state_channel.h>
#include <core/shared_data_hub.h>
#include <ecs/access.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace Corona {

enum class MechanicsField : std::uint32_t {
    None = 0,
    Mass = 1u << 0,
    Restitution = 1u << 1,
    Damping = 1u << 2,
    BodyType = 1u << 3,
    LinearLock = 1u << 4,
    AngularLock = 1u << 5,
    All = Mass | Restitution | Damping | BodyType | LinearLock | AngularLock,
};

constexpr MechanicsField operator|(MechanicsField lhs, MechanicsField rhs) {
    return static_cast<MechanicsField>(static_cast<std::uint32_t>(lhs) |
                                       static_cast<std::uint32_t>(rhs));
}

constexpr bool has_mechanics_field(MechanicsField fields, MechanicsField field) {
    return (static_cast<std::uint32_t>(fields) & static_cast<std::uint32_t>(field)) != 0;
}

struct MechanicsUpdateCommand {
    EntityId mechanics_handle{};
    MechanicsField fields{MechanicsField::None};
    float mass{1.0f};
    float restitution{0.8f};
    float damping{0.99f};
    BodyType body_type{BodyType::Dynamic};
    std::uint8_t linear_lock_mask{0};
    std::uint8_t angular_lock_mask{0};
};

struct MechanicsUpdateKey {
    static std::uintptr_t get(const MechanicsUpdateCommand& command) noexcept {
        return command.mechanics_handle;
    }

    // Queue coalescing and read-your-writes use the same field mask.
    template <typename Target>
    static void project(Target& target, const MechanicsUpdateCommand& next) {
        if (has_mechanics_field(next.fields, MechanicsField::Mass)) target.mass = next.mass;
        if (has_mechanics_field(next.fields, MechanicsField::Restitution)) target.restitution = next.restitution;
        if (has_mechanics_field(next.fields, MechanicsField::Damping)) target.damping = next.damping;
        if (has_mechanics_field(next.fields, MechanicsField::BodyType)) target.body_type = next.body_type;
        if (has_mechanics_field(next.fields, MechanicsField::LinearLock)) target.linear_lock_mask = next.linear_lock_mask;
        if (has_mechanics_field(next.fields, MechanicsField::AngularLock)) target.angular_lock_mask = next.angular_lock_mask;
    }

    static void merge(MechanicsUpdateCommand& pending, const MechanicsUpdateCommand& next) noexcept {
        project(pending, next);
        pending.fields = pending.fields | next.fields;
    }
};

/// 对外的力学参数投影（不含回调与几何句柄）
struct MechanicsSnapshotRow {
    EntityId handle{0};
    float mass{1.0f};
    float restitution{0.8f};
    float damping{0.99f};
    BodyType body_type{BodyType::Dynamic};
    std::uint8_t linear_lock_mask{0};
    std::uint8_t angular_lock_mask{0};
};

struct MechanicsSnapshot {
    std::uint64_t tick{0};
    std::vector<MechanicsSnapshotRow> rows;
};

/// 单消费者命令队列 + 单发布者快照通道
class MechanicsCommandChannel
    : public Kernel::StateChannel<MechanicsSnapshot, MechanicsUpdateCommand, MechanicsUpdateKey> {
   public:
    static MechanicsCommandChannel& instance() {
        if (auto* owned = RuntimeContext::find<MechanicsCommandChannel>()) return *owned;
        static MechanicsCommandChannel legacy;
        return legacy;
    }
};

inline MechanicsSnapshotRow make_mechanics_row(EntityId handle, const MechanicsDevice& device) {
    MechanicsSnapshotRow row;
    row.handle = handle;
    row.mass = device.mass;
    row.restitution = device.restitution;
    row.damping = device.damping;
    row.body_type = device.body_type;
    row.linear_lock_mask = device.linear_lock_mask;
    row.angular_lock_mask = device.angular_lock_mask;
    return row;
}

/// 拥有者线程：从槽位重建整份快照（Mechanics 的写入已经完成之后调用）
inline void publish_mechanics_snapshot() {
    MechanicsCommandChannel::instance().finish_apply();
    MechanicsSnapshot snapshot;
    snapshot.tick = MechanicsCommandChannel::instance().snapshots().revision() + 1;
    for (const auto entity : Corona::Ecs::view<MechanicsDevice>()) {
        const auto handle = Corona::Ecs::to_handle(entity);
        const auto& device = Corona::Ecs::get<MechanicsDevice>(handle);
        if (handle == 0) {
            continue;
        }
        snapshot.rows.push_back(make_mechanics_row(handle, device));
    }
    MechanicsCommandChannel::instance().publish(std::move(snapshot));
}

[[nodiscard]] inline std::optional<MechanicsSnapshotRow> mechanics_row(EntityId handle) {
    return MechanicsCommandChannel::instance().row(handle);
}

/// 已发布快照叠加正在应用、尚未入帧的属性修改。
[[nodiscard]] inline std::optional<MechanicsSnapshotRow> mechanics_view(EntityId handle) {
    return MechanicsCommandChannel::instance().view(handle);
}

}  // namespace Corona
