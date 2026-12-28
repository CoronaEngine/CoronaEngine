#pragma once

#include <cstdint>
#include <string_view>

namespace Corona::Kernel {

class IEventStreamRegistry;
class ISystem;
class FrameParallel;

class ISystemContext {
   public:
    virtual ~ISystemContext() = default;

    virtual IEventStreamRegistry* event_stream_registry() = 0;
    virtual ISystem* get_system(std::string_view name) = 0;

    virtual float get_delta_time() const = 0;
    virtual uint64_t get_frame_number() const = 0;

    /// 当前运行时装配的帧内并行执行器；没有 DAG 或显式串行时为 nullptr。
    virtual FrameParallel* frame_parallel() { return nullptr; }
};

}  // namespace Corona::Kernel
