#pragma once

#include <functional>
#include <string>

namespace Corona::Events {

/// 动态事件 sink：由宿主传输层（CEF V8 桥）安装。publish_dynamic_event 可在任意线程调用，
/// sink 在调用线程上同步执行；未安装 sink 时事件被丢弃。
using DynamicEventSink = std::function<void(const std::string& name, const std::string& json)>;
void set_dynamic_event_sink(DynamicEventSink sink);
void publish_dynamic_event(const std::string& name, const std::string& json);

}  // namespace Corona::Events
