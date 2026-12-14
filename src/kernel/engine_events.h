#pragma once

namespace Corona::Events {

/**
 * @brief 引擎关闭请求事件（广播到所有系统，使用 EventStream）
 */
struct EngineShutdownEvent {
    // Empty event
};

}  // namespace Corona::Events
