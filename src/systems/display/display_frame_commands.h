#pragma once

/// Optics 在 DAG 线程发布 GPU 场景图像。同一窗口仅保留最新一帧。
/// HTML 走独占 CPU 帧读取端，像素不进入命令队列。

#include <kernel/command/command_buffer.h>
#include <systems/common/window/window_key.h>
#include <kernel/entity_id.h>
#include <systems/common/image/published_image.h>

#include <cstdint>
#include <utility>

namespace Corona {

struct OpticsFrameCommand {
    WindowKey window{};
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
        return command.window.generation;
    }
};

class OpticsFrameCommandChannel {
   public:
    using Buffer = Kernel::CommandBuffer<OpticsFrameCommand, OpticsFrameCommand,
                                         Kernel::CoalescePolicy::LatestWins>;
    static OpticsFrameCommandChannel& instance() {
        static OpticsFrameCommandChannel channel;
        return channel;
    }
    [[nodiscard]] Buffer& commands() { return commands_; }

   private:
    Buffer commands_;
};

struct OpticsFramePusher {
    void operator()(OpticsFrameCommand command) const {
        OpticsFrameCommandChannel::instance().commands().push(std::move(command));
    }
};

inline const OpticsFramePusher push_optics_frame{};

}  // namespace Corona
