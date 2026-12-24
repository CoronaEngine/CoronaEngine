#pragma once

/// DisplaySurface 的入站命令通道（P5：退役跨线程同步回调）。
///
/// SDL 窗口管理器负责注册和移除，面板管理器移交一次 CPU 读取端。
/// Display 在 update() 开头按 FIFO 处理。像素由读取端直接取得，不经过命令队列。

#include <kernel/command/command_buffer.h>
#include <systems/common/cpu_frame_mailbox.h>
#include <systems/common/display_surface_lifecycle.h>

#include <cstdint>
#include <future>
#include <mutex>
#include <memory>
#include <optional>

namespace Corona {

struct DisplaySurfaceCommand {
    enum class Kind : std::uint8_t { Changed, Removed, BindCpuView };

    Kind kind{Kind::Changed};
    void* surface{nullptr};
    /// 注册回执（仅 Changed 用；调用方 wait_until 它）
    std::optional<Corona::Display::SurfaceCompletionTicket> registration_ticket;
    /// 拆除回执（仅 Removed 用）
    std::optional<Corona::Display::SurfaceCompletionTicket> removal_ticket;
    /// 拆除完成信号（仅 Removed 用；Display 拆完 swapchain 后兑现）
    std::shared_ptr<std::promise<void>> done;
    // The OS can reuse the same native handle. Zero denotes a legacy, unversioned
    // surface. The reader moves once through this FIFO, never once per paint.
    std::uint64_t surface_generation = 0;
    CpuFrameReader cpu_reader;
    std::optional<Display::SurfaceCompletionTicket> first_present_ticket;
};

struct DisplaySurfaceCommandKey {
    static std::uintptr_t get(const DisplaySurfaceCommand& command) noexcept {
        return reinterpret_cast<std::uintptr_t>(command.surface);
    }
};

class DisplaySurfaceCommandChannel {
   public:
    using Buffer = Kernel::CommandBuffer<DisplaySurfaceCommand, DisplaySurfaceCommandKey,
                                         Kernel::CoalescePolicy::Fifo>;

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
        if (!closed_) return commands_.push(std::move(command));
        cancel_or_remove(command);
        return command.kind == DisplaySurfaceCommand::Kind::Removed;
    }
    void close() {
        std::lock_guard lock(mutex_);
        closed_ = true;
        for (auto& command : commands_.drain()) cancel_or_remove(command);
    }
    [[nodiscard]] auto drain() { return commands_.drain(); }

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
    Buffer commands_;
};

}  // namespace Corona
