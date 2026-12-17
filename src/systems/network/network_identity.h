#pragma once

#include <shared_data_hub.h>
#include <ecs/access.h>
#include <systems/network/protocol.h>
#include <systems/network/sync_codec.h>

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Corona::Network {

struct ActorNetworkIdentity {
    std::string actor_guid;
    bool locally_owned = true;
    EntityId actor_handle = 0;
    EntityId profile_handle = 0;
    EntityId geometry_handle = 0;
    EntityId transform_handle = 0;
    EntityId model_resource_handle = 0;
    EntityId optics_handle = 0;
    EntityId mechanics_handle = 0;
    EntityId acoustics_handle = 0;
    std::int64_t actor_seq = -1;
    std::int64_t profile_seq = -1;
    std::int64_t geometry_seq = -1;
    std::int64_t transform_seq = -1;
    std::int64_t model_resource_seq = -1;
    std::int64_t optics_seq = -1;
    std::int64_t mechanics_seq = -1;
    std::int64_t acoustics_seq = -1;
};

/**
 * @brief GUID ↔ 存储句柄的映射表
 *
 * 线程安全：这张表同时被三类线程访问 ——
 *   - CEF UI 线程 / 引擎主线程：注册与所有权变更（编辑器创建/删除 actor、
 *     协作同步应用远端变更）；
 *   - 网络系统线程：每 tick 用 (storage_id, storage_seq) 反查 guid（sync engine），
 *     以及会话停止时的 clear()。
 * 注册时的身份构建会通过 sync boundary 的 owner 请求完成，调用线程不读组件；
 * 构建完成后仍需要在这里的 mutex_ 下更新表。
 * 因此 actors_ / ownership_overrides_ 的每一次访问都必须在 mutex_ 之下。此前没有任何
 * 同步：插入与全表扫描并发会在迭代中 rehash，clear() 与扫描并发更是直接的 UB。
 *
 * 锁序：mutex_ 之下**不得**再取 SharedDataHub 的槽位锁（身份构建在加锁前由 owner
 * 侧完成），所以本锁永远是最内层。
 */
class NetworkIdentityRegistry {
public:
    explicit NetworkIdentityRegistry(SharedDataHub& hub) : hub_(hub) {}

    /// 注册 actor 身份。
    ///
    /// 身份句柄和序号在 owner 侧构建，再在这里写入受 mutex_ 保护的表；调用方可以像
    /// 同步帧请求一样等待 tick 边界，但不会在调用线程读取 registry。
    bool register_actor(const std::string& actor_guid,
                        EntityId actor_handle,
                        bool locally_owned = true);

    std::optional<ActorNetworkIdentity> resolve_actor(
        const std::string& actor_guid) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = actors_.find(actor_guid);
        if (it == actors_.end()) return std::nullopt;
        return it->second;
    }

    std::string actor_guid_for_storage_seq(StorageID storage_id,
                                           std::uint64_t storage_seq) const {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [guid, identity] : actors_) {
            if (identity_seq(identity, storage_id) == static_cast<std::int64_t>(storage_seq)) {
                return guid;
            }
        }
        return {};
    }

    std::optional<bool> local_ownership_for_storage_seq(
        StorageID storage_id,
        std::uint64_t storage_seq) const {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [guid, identity] : actors_) {
            if (identity_seq(identity, storage_id) == static_cast<std::int64_t>(storage_seq)) {
                return identity.locally_owned;
            }
        }
        return std::nullopt;
    }

    std::optional<std::uint64_t> storage_seq_for_actor_guid(
        StorageID storage_id,
        const std::string& actor_guid) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = actors_.find(actor_guid);
        if (it == actors_.end()) return std::nullopt;
        auto seq = identity_seq(it->second, storage_id);
        if (seq < 0) return std::nullopt;
        return static_cast<std::uint64_t>(seq);
    }

    /// 出站同步帧的身份索引快照：`(storage, seq) → (guid, locally_owned)`。
    ///
    /// 一次锁、O(actors)，由网络线程每帧调用一次；拥有者线程随后做 O(1) 查表。
    /// 这取代了"每个实体在 tick 边界上线性扫描 actors_"的 O(entities×actors) 成本。
    /// 只投影同步关心的两类存储（transform / optics），不复制句柄与其它序号。
    [[nodiscard]] std::vector<SyncIdentityEntry> sync_identity_index() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<SyncIdentityEntry> rows;
        rows.reserve(actors_.size() * 2);
        for (const auto& [guid, identity] : actors_) {
            if (identity.transform_seq >= 0) {
                rows.push_back(SyncIdentityEntry{
                    StorageID::ST_MODEL_TRANSFORM,
                    static_cast<std::uint64_t>(identity.transform_seq), guid,
                    identity.locally_owned});
            }
            if (identity.optics_seq >= 0) {
                rows.push_back(SyncIdentityEntry{StorageID::ST_OPTICS,
                                                 static_cast<std::uint64_t>(identity.optics_seq),
                                                 guid, identity.locally_owned});
            }
        }
        return rows;
    }

    void unregister_actor(const std::string& actor_guid) {
        std::lock_guard<std::mutex> lock(mutex_);
        actors_.erase(actor_guid);
    }

    void set_actor_ownership(const std::string& actor_guid, bool locally_owned) {
        if (actor_guid.empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        ownership_overrides_[actor_guid] = locally_owned;
        auto it = actors_.find(actor_guid);
        if (it != actors_.end()) {
            it->second.locally_owned = locally_owned;
        }
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        actors_.clear();
        ownership_overrides_.clear();
    }

private:
    static std::int64_t identity_seq(const ActorNetworkIdentity& identity,
                                     StorageID storage_id) {
        switch (storage_id) {
        case StorageID::ST_ACTOR:
            return identity.actor_seq;
        case StorageID::ST_GEOMETRY:
            return identity.geometry_seq;
        case StorageID::ST_MODEL_TRANSFORM:
            return identity.transform_seq;
        case StorageID::ST_MODEL_RESOURCE:
            return identity.model_resource_seq;
        case StorageID::ST_OPTICS:
            return identity.optics_seq;
        case StorageID::ST_MECHANICS:
            return identity.mechanics_seq;
        case StorageID::ST_ACOUSTICS:
            return identity.acoustics_seq;
        default:
            return -1;
        }
    }

    SharedDataHub& hub_;
    /// 保护 actors_ 与 ownership_overrides_（见类注释的线程模型与锁序）。
    mutable std::mutex mutex_;
    std::unordered_map<std::string, ActorNetworkIdentity> actors_;
    std::unordered_map<std::string, bool> ownership_overrides_;
};

}  // namespace Corona::Network
