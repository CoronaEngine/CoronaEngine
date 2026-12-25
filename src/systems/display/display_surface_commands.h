#pragma once

/// DisplaySurface 的入站命令通道（P5：退役跨线程同步回调）。
///
/// SDL 窗口管理器负责注册和移除，面板管理器移交一次 CPU 读取端。
/// Display 在 update() 开头按 FIFO 处理。像素由读取端直接取得，不经过命令队列。

#include <systems/common/window/window_key.h>
#include <systems/common/cpu_frame_mailbox.h>
#include <systems/common/display_surface_lifecycle.h>

#include <cstdint>
#include <future>
#include <mutex>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace Corona {

struct DisplaySurfaceCommand {
    enum class Kind : std::uint8_t { Changed, Removed, BindCpuView, Unbind };

    Kind kind{Kind::Changed};
    void* surface{nullptr};
    /// 注册回执（仅 Changed 用；调用方 wait_until 它）
    std::optional<Corona::Display::SurfaceCompletionTicket> registration_ticket;
    /// 拆除回执（仅 Removed 用）
    std::optional<Corona::Display::SurfaceCompletionTicket> removal_ticket;
    /// 拆除完成信号（仅 Removed 用；Display 拆完 swapchain 后兑现）
    std::shared_ptr<std::promise<void>> done;
    WindowKey window{};
    LayerId layer{LayerId::Second};
    std::uint64_t revision{1};
    CpuFrameReader cpu_reader;
    std::optional<Display::SurfaceCompletionTicket> first_present_ticket;
};

// Lifecycle operations are never coalesced or dropped on overflow. Switching
// batches under the same lock as close() ensures that every ticket is settled.
class DisplaySurfaceCommandChannel {
   public:
    static DisplaySurfaceCommandChannel& instance() {
        static DisplaySurfaceCommandChannel channel;
        return channel;
    }

    // Serialize the final drain with submitters. A removal submitted after
    // closure is already safe because closure follows GPU teardown.
    void open() {
        std::lock_guard lock(mutex_);
        closed_ = false;
    }
    [[nodiscard]] bool submit(DisplaySurfaceCommand command) {
        std::lock_guard lock(mutex_);
        if (!closed_) {
            commands_.push_back(std::move(command));
            return true;
        }
        cancel_or_remove(command);
        return command.kind == DisplaySurfaceCommand::Kind::Removed;
    }
    void close() {
        std::lock_guard lock(mutex_);
        closed_ = true;
        for (auto& command : commands_) cancel_or_remove(command);
        commands_.clear();
    }
    [[nodiscard]] auto drain() {
        std::lock_guard lock(mutex_);
        std::vector<DisplaySurfaceCommand> batch;
        batch.swap(commands_);
        return batch;
    }

   private:
    static void cancel_or_remove(const DisplaySurfaceCommand& command) {
        if (command.registration_ticket) command.registration_ticket->cancel("Display closed");
        if (command.first_present_ticket) command.first_present_ticket->cancel("Display closed");
        if (command.removal_ticket) command.removal_ticket->succeed();
        if (command.done) {
            try { command.done->set_value(); } catch (const std::future_error&) {}
        }
    }
    std::mutex mutex_;
    bool closed_ = true;
    std::vector<DisplaySurfaceCommand> commands_;
};

}  // namespace Corona
