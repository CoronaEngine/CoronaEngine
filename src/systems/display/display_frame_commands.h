#pragma once

/// 帧就绪的入站命令通道（P5：彻底移除跨线程同步回调）。
///
/// 语义类别：Handoff / Lease（帧所有权交给 Display），不是配置命令。
///
/// `OpticsFrameCommand` 由 Optics 在 DAG 线程 push；`UIFrameCommand` 由
/// VulkanBackend 在**主线程** push。发布方只 push，Display 在自己的 update()
/// 里 drain 并处理。
///
/// 帧命令是"最新覆盖"语义（同 surface 只保留最后一帧），被覆盖帧的
/// PublishedImage 令牌随命令析构自然释放。

#include <kernel/command/command_buffer.h>
#include <kernel/core/runtime_context.h>
#include <kernel/entity_id.h>
#include <systems/display/published_image.h>
#include <systems/ui/ui_surface_lifecycle.h>

#include <cstdint>
#include <optional>

namespace Corona {

struct OpticsFrameCommand {
    void* surface{nullptr};
    EntityId image_handle{0};
    std::uint64_t frame_index{0};
    std::uint32_t width{0};
    std::uint32_t height{0};
    std::uint32_t viewport_x{0};
    std::uint32_t viewport_y{0};
    std::uint32_t viewport_width{0};
    std::uint32_t viewport_height{0};
    Systems::Detail::PublishedImage published_image;

    static std::uintptr_t get(const OpticsFrameCommand& command) noexcept {
        return reinterpret_cast<std::uintptr_t>(command.surface);
    }
};

struct UIFrameCommand {
    void* surface{nullptr};
    EntityId image_handle{0};
    std::uint64_t frame_index{0};
    std::uint32_t width{0};
    std::uint32_t height{0};
    std::optional<Systems::UI::SurfaceCompletionTicket> first_present_ticket;
    Systems::Detail::PublishedImage published_image;

    static std::uintptr_t get(const UIFrameCommand& command) noexcept {
        return reinterpret_cast<std::uintptr_t>(command.surface);
    }

    static void merge(UIFrameCommand& pending, const UIFrameCommand& next) {
        // The producer attaches its first-present receipt only once. Keep it
        // when newer frames replace the image before Display drains this queue.
        // A replacement image allocation owns a separate surface lifetime.
        auto first_present = pending.image_handle == next.image_handle
            ? pending.first_present_ticket : std::nullopt;
        pending = next;
        if (!pending.first_present_ticket) {
            pending.first_present_ticket = std::move(first_present);
        }
    }
};

class OpticsFrameCommandChannel {
   public:
    using Buffer = Kernel::CommandBuffer<OpticsFrameCommand, OpticsFrameCommand,
                                         Kernel::CoalescePolicy::LatestWins>;
    static OpticsFrameCommandChannel& instance() {
        if (auto* owned = RuntimeContext::find<OpticsFrameCommandChannel>()) return *owned;
        static OpticsFrameCommandChannel legacy;
        return legacy;
    }
    [[nodiscard]] Buffer& commands() { return commands_; }

   private:
    Buffer commands_;
};

class UIFrameCommandChannel {
   public:
    using Buffer = Kernel::CommandBuffer<UIFrameCommand, UIFrameCommand,
                                         Kernel::CoalescePolicy::LatestWins>;
    static UIFrameCommandChannel& instance() {
        if (auto* owned = RuntimeContext::find<UIFrameCommandChannel>()) return *owned;
        static UIFrameCommandChannel legacy;
        return legacy;
    }
    [[nodiscard]] Buffer& commands() { return commands_; }

   private:
    Buffer commands_;
};

/// 允许发布点写成 `push_optics_frame({...});`（花括号实参无需显式类型）
struct OpticsFramePusher {
    void operator()(OpticsFrameCommand command) const {
        OpticsFrameCommandChannel::instance().commands().push(std::move(command));
    }
};

struct UIFramePusher {
    void operator()(UIFrameCommand command) const {
        UIFrameCommandChannel::instance().commands().push(std::move(command));
    }
};

inline const OpticsFramePusher push_optics_frame{};
inline const UIFramePusher push_ui_frame{};

}  // namespace Corona
