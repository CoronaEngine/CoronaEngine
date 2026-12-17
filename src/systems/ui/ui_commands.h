#pragma once

/// UI 的入站命令通道。
///
/// 跨线程请求（例如脚本线程通知 UI 显示窗口）只 push；UiSystem 在自己的
/// update() 线程 drain 后执行，避免在发布线程直接碰 SDL。

#include <kernel/command/command_buffer.h>
#include <kernel/core/runtime_context.h>

namespace Corona {

/// 请求显示主窗口（脚本运行时启动完成后由脚本线程投递）。
struct UiShowWindowCommand {};

class UiCommandChannel {
   public:
    using Buffer = Kernel::CommandBuffer<UiShowWindowCommand,
                                         Kernel::CommandKey<UiShowWindowCommand>,
                                         Kernel::CoalescePolicy::Fifo>;

    static UiCommandChannel& instance() {
        if (auto* owned = RuntimeContext::find<UiCommandChannel>()) return *owned;
        static UiCommandChannel legacy;
        return legacy;
    }

    [[nodiscard]] Buffer& commands() { return commands_; }

   private:
    Buffer commands_;
};

}  // namespace Corona
