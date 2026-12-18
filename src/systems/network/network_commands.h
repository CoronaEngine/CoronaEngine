#pragma once

/// NetworkSystem 的只读跨线程状态投影。
///
/// CEF（编辑器线程）此前直接调用 `NetworkSystem` 的 getter 约 40 次；现在只读取由
/// `NetworkSystem::update` 发布的 `NetworkStateChannel` 快照。
///
/// 仓库内已没有 `NetworkCommand` / `NetworkCommandChannel` / `NetworkReplyQueue` 的
/// 生产者，因此控制命令层已删除；`NetworkSystem` 的原生调用契约仍保留在
/// `network_system.h` 中。

#include <kernel/command/snapshot_channel.h>
#include <kernel/core/runtime_context.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Corona::Network {

/// 发现到的一个对端（CEF 的网络面板直接渲染这些字段）
struct NetworkPeerRow {
    std::string ip;
    std::string name;
    std::string role;       ///< none / host / client
    std::string stable_id;
    std::uint16_t port{0};
    std::uint64_t project_id{0};
    std::uint64_t last_seen_ms{0};
};

/// 会话状态投影。只放宽需要被编辑器看到的字段。
struct NetworkStateSnapshot {
    bool active{false};
    std::string role;               ///< none / host / client
    std::size_t peer_count{0};
    std::string host_address;
    std::string local_peer_id;      ///< 本机在网络里的稳定 ID
    std::uint16_t host_port{0};
    std::uint16_t listen_port{0};
    std::vector<NetworkPeerRow> peers;
};

/// 语义类别：Snapshot（只读状态投影），不是命令通道。
class NetworkStateChannel {
   public:
    static NetworkStateChannel& instance() {
        if (auto* owned = RuntimeContext::find<NetworkStateChannel>()) return *owned;
        static NetworkStateChannel legacy;
        return legacy;
    }

    [[nodiscard]] Kernel::SnapshotChannel<NetworkStateSnapshot>& snapshots() { return snapshots_; }

   private:
    Kernel::SnapshotChannel<NetworkStateSnapshot> snapshots_;
};

}  // namespace Corona::Network
