#pragma once

/// 入站命令队列：**单消费者**（拥有数据的 DAG 系统），多生产者（CEF / 脚本 / 网络 / 主线程）。
///
/// 设计要点（见 docs/dag-command-vs-event.md 第 2.1 节）：
/// - 连续量用 LatestWins：按 key 合并，只保留最新一条（相机拖拽、滑条）。
/// - 离散量用 Fifo：按序全量投递，队列满时拒绝并计数（创建、销毁、显隐）。
/// - Fifo 按持锁入队顺序出队，LatestWins 按每个 key 最后一次更新的顺序出队。
/// - peek() 给"读己之写"提供待提交视图，替代过去散落在各处的 requested_* 镜像 map。
///
/// 线程模型：内部一把 std::mutex。push()/peek()/size() 可在任意线程调用，
/// drain() 只允许消费线程调用（由调用方保证，P0 先靠纪律，后续可用
/// ThreadAffinity 断言收紧）。
///
/// 用法：
/// @code
///   struct CameraMoveCommand { EntityId camera_handle; ... };
///   struct CameraMoveKey {
///       static std::uintptr_t get(const CameraMoveCommand& c) noexcept { return c.camera_handle; }
///   };
///   using CameraMoveBuffer =
///       Dispatch::Queue<CameraMoveCommand, CameraMoveKey, Dispatch::CoalescePolicy::LatestWins>;
/// @endcode

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <list>
#include <iterator>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Corona::Dispatch {

enum class Update { Inserted, Replaced, Evicted };

/// 合并策略
enum class CoalescePolicy : std::uint8_t {
    Fifo,        ///< 离散命令：按序全量投递，队列满时拒绝新命令
    LatestWins,  ///< 连续命令：同一个 key 只保留最新一条，队列满时挤掉最旧的 key
};

/// 合并键提取器（默认：整条队列共用一个 key，只适用于全局唯一状态）
template <typename Command>
struct CommandKey {
    static std::uintptr_t get(const Command&) noexcept { return 0; }
};

/**
 * @brief 有界、线程安全、单消费者的入站命令队列
 *
 * @tparam Command 命令值类型（按值传递，不含裸指针）
 * @tparam KeyOf   合并键提取器，需提供 static std::uintptr_t get(const Command&)
 * @tparam Policy  合并策略，见 CoalescePolicy
 */
template <typename Command,
          typename KeyOf = CommandKey<Command>,
          CoalescePolicy Policy = CoalescePolicy::Fifo>
class Queue {
   public:
    /// 计数器快照（读一次是一致的一组值）
    struct Stats {
        std::uint64_t pushed{0};     ///< 成功入队次数
        std::uint64_t drained{0};    ///< 成功出队的命令数
        std::uint64_t coalesced{0};  ///< 被更新的同 key 命令覆盖掉的旧命令数
        std::uint64_t dropped{0};    ///< 因容量上限被丢弃 / 拒绝的命令数
        std::uint64_t applied{0};    ///< FIFO commands retired by an acknowledging owner
    };

    explicit Queue(std::size_t capacity = kDefaultCapacity)
        : capacity_(capacity == 0 ? 1 : capacity) {}

    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;

    // ---------------------------------------------------------------- 生产者

    /**
     * @brief 入队一条命令（任意线程）
     * @return Fifo：队列满时返回 false（命令被拒绝）；LatestWins：总是返回 true
     *         （必要时挤掉最旧的 key，计入 Stats::dropped）
     */
    bool push(Command command) {
        if constexpr (Policy == CoalescePolicy::LatestWins) {
            (void)upsert(std::move(command));
            return true;
        } else {
            return push_batch(std::span<Command>(&command, 1));
        }
    }

    // Index the last-write order. Refreshing a key moves its node without
    // reallocating it. Eviction no longer scans the queue, and drain is linear.
    [[nodiscard]] Update upsert(Command command) requires(Policy == CoalescePolicy::LatestWins) {
        const auto key = KeyOf::get(command);
        std::lock_guard lock(mutex_);
        if (const auto it = latest_.find(key); it != latest_.end()) {
            auto node = it->second;
            if constexpr (requires(Command& pending, const Command& next) { KeyOf::merge(pending, next); }) {
                KeyOf::merge(*node, command);
            } else {
                *node = std::move(command);
            }
            ordered_.splice(ordered_.end(), ordered_, node);
            ++stats_.pushed;
            ++stats_.coalesced;
            return Update::Replaced;
        }
        ordered_.push_back(std::move(command));
        try {
            latest_.emplace(key, std::prev(ordered_.end()));
        } catch (...) {
            ordered_.pop_back();
            throw;
        }
        ++stats_.pushed;
        if (latest_.size() <= capacity_) return Update::Inserted;
        latest_.erase(KeyOf::get(ordered_.front()));
        ordered_.pop_front();
        ++stats_.dropped;
        return Update::Evicted;
    }

    // One lock per FIFO batch. A capacity rejection leaves every input intact.
    [[nodiscard]] bool push_batch(std::span<Command> commands)
        requires(Policy == CoalescePolicy::Fifo)
    {
        std::lock_guard lock(mutex_);
        if (commands.size() > capacity_ - fifo_.size()) {
            stats_.dropped += commands.size();
            return false;
        }
        for (auto& command : commands) {
            fifo_.push_back(std::move(command));
            ++stats_.pushed;
        }
        return true;
    }

    // ---------------------------------------------------------------- 消费者

    /// 取出当前所有命令并清空队列（消费线程）
    [[nodiscard]] std::vector<Command> drain() {
        std::vector<Command> out;
        if constexpr (Policy == CoalescePolicy::Fifo) {
            std::lock_guard lock(mutex_);
            fifo_.swap(out);
            stats_.drained += out.size();
        } else {
            drain_into(out);
        }
        return out;
    }

    /// 取出到调用方持有的容器（避免每 tick 新分配）
    void drain_into(std::vector<Command>& out) {
        out.clear();
        std::lock_guard<std::mutex> lock(mutex_);

        if constexpr (Policy == CoalescePolicy::LatestWins) {
            out.reserve(ordered_.size());
            for (auto& command : ordered_) out.push_back(std::move(command));
            latest_.clear();
            ordered_.clear();
        } else {
            out.reserve(fifo_.size());
            for (auto& command : fifo_) {
                out.push_back(std::move(command));
            }
            fifo_.clear();
        }

        stats_.drained += out.size();
    }

    // ---------------------------------------------------------------- 查询

    /**
     * @brief 读取尚未被消费的最新命令（任意线程）
     *
     * 这就是"读己之写"的待提交视图：写命令的线程可以在下一 tick 消费前
     * 读到自己刚提交的值，而不必等待 DAG 应用。
     */
    [[nodiscard]] std::optional<Command> peek(std::uintptr_t key) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if constexpr (Policy == CoalescePolicy::LatestWins) {
            auto it = latest_.find(key);
            if (it != latest_.end()) {
                return *it->second;
            }
            return std::nullopt;
        } else {
            for (const auto& command : fifo_) {
                if (KeyOf::get(command) == key) {
                    return command;
                }
            }
            return std::nullopt;
        }
    }

    /// 丢弃某个 key 的未消费命令（槽位销毁时调用，避免向死实体写）
    bool erase(std::uintptr_t key) {
        std::lock_guard<std::mutex> lock(mutex_);
        if constexpr (Policy == CoalescePolicy::LatestWins) {
            auto it = latest_.find(key);
            if (it == latest_.end()) return false;
            ordered_.erase(it->second);
            latest_.erase(it);
            return true;
        } else {
            const auto before = fifo_.size();
            fifo_.erase(std::remove_if(fifo_.begin(), fifo_.end(),
                                       [key](const Command& command) {
                                           return KeyOf::get(command) == key;
                                       }),
                        fifo_.end());
            return fifo_.size() != before;
        }
    }

    // Copy coalesced patches without consuming the owner's batch or changing statistics.
    [[nodiscard]] std::unordered_map<std::uintptr_t, Command> copy_latest() const
        requires (Policy == CoalescePolicy::LatestWins) {
        std::lock_guard lock(mutex_);
        std::unordered_map<std::uintptr_t, Command> result;
        result.reserve(latest_.size());
        for (const auto& [key, entry] : latest_) result.emplace(key, *entry);
        return result;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if constexpr (Policy == CoalescePolicy::LatestWins) {
            return latest_.size();
        } else {
            return fifo_.size();
        }
    }

    [[nodiscard]] bool empty() const { return size() == 0; }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    // Only the owner knows when a drained FIFO batch has actually finished.
    // Budgeted consumers acknowledge the processed prefix, including skips.
    void acknowledge(std::size_t count) requires(Policy == CoalescePolicy::Fifo) {
        std::lock_guard lock(mutex_);
        stats_.applied += count;
    }

    [[nodiscard]] Stats stats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        latest_.clear();
        fifo_.clear();
        ordered_.clear();
    }

    static constexpr std::size_t kDefaultCapacity = 4096;

   private:
    mutable std::mutex mutex_;
    std::size_t capacity_;
    std::vector<Command> fifo_;
    std::list<Command> ordered_;
    std::unordered_map<std::uintptr_t, typename std::list<Command>::iterator> latest_;
    Stats stats_{};
};

}  // namespace Corona::Dispatch
