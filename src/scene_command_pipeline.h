#pragma once

#include <array>

#include <kernel/core/runtime_context.h>

namespace Corona {

/// 场景写入命令的共享管线：拥有固定的 tick 边界阶段顺序。
///
/// 四个阶段现在是各自的 `CommandBuffer`，本类只负责按顺序应用它们；物理队列不合并且
/// 各通道的合并策略保持不变。实例由运行时的 `RuntimeContext` 拥有；测试/装配前没有
/// 上下文时回退到进程级实例。
class SceneCommandPipeline {
   public:
    using PhaseFn = bool (*)();
    using PhaseList = std::array<PhaseFn, 4>;

    SceneCommandPipeline();
    explicit SceneCommandPipeline(PhaseList phases);

    static SceneCommandPipeline& instance();

    /// 记录一次 tick 边界，然后按声明顺序执行四个阶段。
    bool apply_tick_boundary();

   private:
    PhaseList phases_;
};

}  // namespace Corona
