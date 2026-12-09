#pragma once

/// SceneDevice 的跨线程交互边界。
///
/// 职责划分（唯一权威 + 派生缓存）：
///   - **成员关系权威**：`Ecs::SceneMember`（entity → scene/order/kind）+ 场景实体的
///     `Children`。actor 与 camera 共用同一套关系。只有 `ActorWorld` 写它。
///   - **派生缓存**：`SceneDevice::actor_handles / camera_handles`。只由
///     `rebuild_scene_member_cache()` 在 tick 边界按权威重建；系统只读，任何地方不得直接写。
///   - **场景自身状态**：enabled / simulation_enabled / environment / active_camera_handle，
///     由本通道写。
///   - **Geometry 拥有**：`Ecs::SceneBounds`（场景包围盒），外部只读。
///
/// 这条通道只承载外部拥有的那部分。此前 `Scene::add_actor()` 等 11 个 setter
/// 直接在调用者线程（CEF / 脚本 / 主线程）上 `acquire_write()` 写槽位，
/// 与 Geometry 的写形成无仲裁竞争。
///
/// 为什么是 **Fifo**：成员的增删顺序有意义（add 之后紧跟 remove 不能合并）。
/// 为什么应用在 **tick 边界**：Mechanics 在 DAG 里排在 Geometry 之前，
/// 若在 Geometry::update 里应用，Mechanics 会晚一帧看到成员变更。

#include <corona/ecs/actor_world.h>
#include <corona/kernel/runtime_context.h>
#include <corona/kernel/command/command_buffer.h>
#include <corona/kernel/runtime_context.h>
#include <corona/shared_data_hub.h>
#include <corona/kernel/runtime_context.h>

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace Corona {

/// SceneDevice 外部可写字段的操作种类。
/// 成员类命令只改权威关系（SceneMember/Children），缓存由边界统一重建。
enum class SceneCommandKind : std::uint8_t {
    SetEnabled,            ///< flag -> enabled
    SetSimulationEnabled,  ///< flag -> simulation_enabled
    SetEnvironment,        ///< target -> environment（0 表示解绑）
    AddActor,              ///< target -> SceneMember(kind=Actor) + Children
    RemoveActor,           ///< target -> detach from its scene
    ClearActors,           ///< 移除该场景的全部 actor 成员
    AddCamera,             ///< target -> SceneMember(kind=Camera) + Children；active 为空时顺带选中
    RemoveCamera,          ///< target -> detach from its scene（相机实体仍在）
    ClearCameras,          ///< 移除该场景的全部 camera 成员
    /// 销毁关系实体本身（不触碰 device 实体；device 由结构命令销毁）。
    DestroyActor,          ///< target -> destroy the ActorWorld relation entity
    DestroyCamera,         ///< target -> destroy the camera relation entity
    DestroyScene,          ///< 销毁该场景的关系实体及其全部成员关系实体
    SetActiveCamera,       ///< target -> active_camera_handle
};

struct SceneCommand {
    EntityId scene_handle{};
    SceneCommandKind kind{SceneCommandKind::SetEnabled};
    /// actor / camera / environment 的槽位句柄；标量命令为 0。
    std::uintptr_t target{};
    /// 布尔型命令的取值。
    bool flag{true};
};

struct SceneCommandKey {
    static std::uintptr_t get(const SceneCommand& command) noexcept {
        return command.scene_handle;
    }
};

class SceneCommandChannel {
   public:
    using Buffer = Kernel::CommandBuffer<SceneCommand, SceneCommandKey,
                                         Kernel::CoalescePolicy::Fifo>;

    static SceneCommandChannel& instance() {
        if (auto* owned = RuntimeContext::find<SceneCommandChannel>()) return *owned;
        static SceneCommandChannel legacy;
        return legacy;
    }

    [[nodiscard]] Buffer& commands() { return commands_; }

   private:
    Buffer commands_;
};

/// 入队一条场景命令（任意线程）。
inline void push_scene_command(EntityId scene_handle, SceneCommandKind kind,
                               std::uintptr_t target = 0, bool flag = true) {
    if (scene_handle == 0) {
        return;
    }
    SceneCommand command{};
    command.scene_handle = scene_handle;
    command.kind = kind;
    command.target = target;
    command.flag = flag;
    SceneCommandChannel::instance().commands().push(command);
}

/// 按权威关系重建 SceneDevice 的成员缓存。
///
/// `actor_handles / camera_handles` 是**派生缓存**：只有本函数写它们，系统只读。
/// 顺序按 `SceneMember.order` 稳定排序；重建后 order 归一为各列表内下标。
/// 成员关系本身只存在于 `SceneMember` + 场景实体的 `Children`。
inline void rebuild_scene_member_cache(Corona::SceneDevice& scene, Ecs::Entity scene_entity) {
    scene.actor_handles.clear();
    scene.camera_handles.clear();
    auto& world = Ecs::World::instance();
    const auto* children = world.try_get<Ecs::Children>(scene_entity);
    if (children == nullptr) {
        return;
    }

    std::vector<std::pair<std::uint32_t, Ecs::Entity>> actors;
    std::vector<std::pair<std::uint32_t, Ecs::Entity>> cameras;
    actors.reserve(children->value.size());
    for (const auto child : children->value) {
        const auto* member = world.try_get<Ecs::SceneMember>(child);
        if (member == nullptr || member->scene != scene_entity) {
            continue;
        }
        auto& bucket = member->kind == Ecs::SceneMemberKind::Camera ? cameras : actors;
        bucket.emplace_back(member->order, child);
    }
    const auto by_order = [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; };
    std::stable_sort(actors.begin(), actors.end(), by_order);
    std::stable_sort(cameras.begin(), cameras.end(), by_order);

    auto& actors_world = Ecs::ActorWorld::instance();
    scene.actor_handles.reserve(actors.size());
    for (const auto& entry : actors) {
        const EntityId handle = actors_world.handle_of(entry.second);
        if (handle == kInvalidEntity) {
            continue;
        }
        world.get<Ecs::SceneMember>(entry.second).order =
            static_cast<std::uint32_t>(scene.actor_handles.size());
        scene.actor_handles.push_back(handle);
    }
    scene.camera_handles.reserve(cameras.size());
    for (const auto& entry : cameras) {
        const EntityId handle = actors_world.handle_of(entry.second);
        if (handle == kInvalidEntity) {
            continue;
        }
        world.get<Ecs::SceneMember>(entry.second).order =
            static_cast<std::uint32_t>(scene.camera_handles.size());
        scene.camera_handles.push_back(handle);
    }
}

/// 应用入站场景命令（tick 边界阶段；DAG 降级路径由 GeometrySystem::update 兜底）。
///
/// 成员类命令只改权威关系；处理完本批命令后，对涉及的场景各重建一次缓存。
/// 幂等：没有命令时直接返回 false，不拿任何锁。
inline bool apply_pending_scene_commands() {
    auto commands = SceneCommandChannel::instance().commands().drain();
    if (commands.empty()) {
        return false;
    }

    std::vector<EntityId> touched_scenes;
    const auto touch = [&touched_scenes](EntityId scene_handle) {
        if (scene_handle == kInvalidEntity) {
            return;
        }
        if (std::find(touched_scenes.begin(), touched_scenes.end(), scene_handle) ==
            touched_scenes.end()) {
            touched_scenes.push_back(scene_handle);
        }
    };
    const auto next_member_order = [](Ecs::Entity scene_entity) -> std::uint32_t {
        const auto* children = Ecs::World::instance().try_get<Ecs::Children>(scene_entity);
        return children != nullptr ? static_cast<std::uint32_t>(children->value.size()) : 0u;
    };
    // 跨场景移动时，旧场景的缓存也必须重建；SceneTag 保存了场景句柄。
    const auto touch_previous_scene = [&touch](Ecs::Entity entity, Ecs::Entity scene_entity) {
        auto& world = Ecs::World::instance();
        const auto* member = world.try_get<Ecs::SceneMember>(entity);
        if (member == nullptr || member->scene == scene_entity) {
            return;
        }
        if (const auto* tag = world.try_get<Ecs::SceneTag>(member->scene); tag != nullptr) {
            touch(static_cast<EntityId>(tag->scene_id));
        }
    };

    for (const auto& command : commands) {
        // 关系实体的销毁不依赖 SceneDevice：结构销毁在本批之前已经应用（边界先结构后场景），
        // 所以这两种命令必须在 SceneDevice 缺失时仍然执行。
        if (command.kind == SceneCommandKind::DestroyActor ||
            command.kind == SceneCommandKind::DestroyCamera) {
            if (command.target != 0) {
                auto& actors = Ecs::ActorWorld::instance();
                actors.bind_owner_thread();
                const auto entity = actors.find(static_cast<EntityId>(command.target));
                if (entity != Ecs::kNullEntity) {
                    actors.destroy_relation_entity(entity);
                }
            }
            touch(command.scene_handle);
            if (Ecs::try_get<Corona::SceneDevice>(command.scene_handle) == nullptr) {
                continue;
            }
        } else if (command.kind == SceneCommandKind::DestroyScene) {
            auto& actors = Ecs::ActorWorld::instance();
            actors.bind_owner_thread();
            const auto scene_entity = actors.find(command.scene_handle);
            if (scene_entity != Ecs::kNullEntity) {
                actors.destroy_relation_entity(scene_entity);
            }
            if (auto* scene = Ecs::try_get<Corona::SceneDevice>(command.scene_handle);
                scene != nullptr) {
                scene->actor_handles.clear();
                scene->camera_handles.clear();
                scene->active_camera_handle = 0;
            }
            touched_scenes.erase(
                std::remove(touched_scenes.begin(), touched_scenes.end(), command.scene_handle),
                touched_scenes.end());
            continue;
        }

        auto* scene = Ecs::try_get<Corona::SceneDevice>(command.scene_handle);
        if (scene == nullptr) {
            continue;  // 场景已销毁：命令随场景一起作废
        }
        switch (command.kind) {
            case SceneCommandKind::SetEnabled:
                scene->enabled = command.flag;
                break;
            case SceneCommandKind::SetSimulationEnabled:
                scene->simulation_enabled = command.flag;
                break;
            case SceneCommandKind::SetEnvironment:
                scene->environment = command.target;
                break;
            case SceneCommandKind::AddActor: {
                if (command.target == 0) break;
                auto& actors = Ecs::ActorWorld::instance();
                actors.bind_owner_thread();
                const auto scene_entity = actors.ensure_scene(command.scene_handle);
                const auto actor_entity = actors.ensure_actor(static_cast<EntityId>(command.target));
                touch_previous_scene(actor_entity, scene_entity);
                actors.attach_to_scene(actor_entity, scene_entity, next_member_order(scene_entity),
                                       Ecs::SceneMemberKind::Actor);
                touch(command.scene_handle);
                break;
            }
            case SceneCommandKind::RemoveActor: {
                if (command.target == 0) break;
                auto& actors = Ecs::ActorWorld::instance();
                actors.bind_owner_thread();
                actors.ensure_scene(command.scene_handle);
                const auto actor_entity = actors.find(static_cast<EntityId>(command.target));
                if (actor_entity != Ecs::kNullEntity) {
                    actors.detach_from_scene(actor_entity);
                }
                touch(command.scene_handle);
                break;
            }
            case SceneCommandKind::ClearActors: {
                auto& actors = Ecs::ActorWorld::instance();
                auto& world = Ecs::World::instance();
                actors.bind_owner_thread();
                const auto scene_entity = actors.ensure_scene(command.scene_handle);
                if (const auto* children = world.try_get<Ecs::Children>(scene_entity);
                    children != nullptr) {
                    const auto copy = children->value;
                    for (const auto child : copy) {
                        const auto* member = world.try_get<Ecs::SceneMember>(child);
                        if (member != nullptr && member->kind == Ecs::SceneMemberKind::Actor) {
                            actors.detach_from_scene(child);
                        }
                    }
                }
                touch(command.scene_handle);
                break;
            }
            case SceneCommandKind::AddCamera: {
                if (command.target == 0) break;
                auto& actors = Ecs::ActorWorld::instance();
                actors.bind_owner_thread();
                const auto scene_entity = actors.ensure_scene(command.scene_handle);
                const auto camera_entity =
                    actors.ensure_entity(static_cast<EntityId>(command.target));
                touch_previous_scene(camera_entity, scene_entity);
                actors.attach_to_scene(camera_entity, scene_entity, next_member_order(scene_entity),
                                       Ecs::SceneMemberKind::Camera);
                touch(command.scene_handle);
                break;
            }
            case SceneCommandKind::RemoveCamera: {
                if (command.target == 0) break;
                auto& actors = Ecs::ActorWorld::instance();
                actors.bind_owner_thread();
                actors.ensure_scene(command.scene_handle);
                const auto camera_entity = actors.find(static_cast<EntityId>(command.target));
                if (camera_entity != Ecs::kNullEntity) {
                    actors.detach_from_scene(camera_entity);
                }
                touch(command.scene_handle);
                break;
            }
            case SceneCommandKind::ClearCameras: {
                auto& actors = Ecs::ActorWorld::instance();
                auto& world = Ecs::World::instance();
                actors.bind_owner_thread();
                const auto scene_entity = actors.ensure_scene(command.scene_handle);
                if (const auto* children = world.try_get<Ecs::Children>(scene_entity);
                    children != nullptr) {
                    const auto copy = children->value;
                    for (const auto child : copy) {
                        const auto* member = world.try_get<Ecs::SceneMember>(child);
                        if (member != nullptr && member->kind == Ecs::SceneMemberKind::Camera) {
                            actors.detach_from_scene(child);
                        }
                    }
                }
                touch(command.scene_handle);
                break;
            }
            case SceneCommandKind::SetActiveCamera:
                scene->active_camera_handle = command.target;
                break;
        }
    }

    if (touched_scenes.empty()) {
        return true;
    }

    // 缓存每个边界只重建一次；active camera 的失效回退也在这里收口。
    auto& actors = Ecs::ActorWorld::instance();
    for (const auto scene_handle : touched_scenes) {
        auto* scene = Ecs::try_get<Corona::SceneDevice>(scene_handle);
        if (scene == nullptr) continue;
        const auto scene_entity = actors.find(scene_handle);
        if (scene_entity == Ecs::kNullEntity) continue;
        rebuild_scene_member_cache(*scene, scene_entity);

        const bool active_valid =
            scene->active_camera_handle != 0 &&
            std::find(scene->camera_handles.begin(), scene->camera_handles.end(),
                      scene->active_camera_handle) != scene->camera_handles.end();
        if (!active_valid) {
            scene->active_camera_handle =
                scene->camera_handles.empty() ? 0 : scene->camera_handles.front();
        }
    }
    return true;
}

}  // namespace Corona
