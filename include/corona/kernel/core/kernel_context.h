#pragma once

#include <corona/kernel/runtime_context.h>

#include <memory>

#include "../event/i_event_bus.h"
#include "../event/i_event_stream.h"
#include "../system/i_system_manager.h"

namespace Corona::Kernel {

class KernelContext {
   public:
    /// 活动上下文拥有时返回它持有的实例；否则回退到进程级实例。
    static KernelContext& instance();

    bool initialize();
    void shutdown();

    IEventBus* event_bus() const { return event_bus_.get(); }
    IEventBusStream* event_stream() const { return event_stream_.get(); }
    ISystemManager* system_manager() const { return system_manager_.get(); }

    KernelContext() = default;
    /// 析构时收掉事件总线与系统管理器：确定性退出，不留给进程静态析构。
    ~KernelContext();
    KernelContext(const KernelContext&) = delete;
    KernelContext& operator=(const KernelContext&) = delete;
    KernelContext(KernelContext&&) = delete;
    KernelContext& operator=(KernelContext&&) = delete;

    std::unique_ptr<IEventBus> event_bus_;
    std::unique_ptr<IEventBusStream> event_stream_;
    std::unique_ptr<ISystemManager> system_manager_;
    bool initialized_ = false;
};

}  // namespace Corona::Kernel