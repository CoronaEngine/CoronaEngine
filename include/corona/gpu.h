#pragma once

#include <Horizon.h>

#include <atomic>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>

namespace Corona::Gpu {
using ::ComputePipeline;
using ::HardwareDisplayer;
using ::RasterPipeline;
using Format = ::HardwareImage::Format;

enum BufferUsageFlags : unsigned {
    BufferUsage_TransferSrc = 1,
    BufferUsage_TransferDst = 2,
    BufferUsage_Storage = 4,
    BufferUsage_Vertex = 8,
    BufferUsage_Index = 16,
    BufferUsage_Indirect = 32,
};
constexpr BufferUsageFlags operator|(BufferUsageFlags a, BufferUsageFlags b) {
    return static_cast<BufferUsageFlags>(unsigned(a) | unsigned(b));
}
enum class CpuAccessMode { None,
                           Read,
                           Write };
struct BufferDesc {
    uint64_t element_count{};
    uint32_t element_size{};
    BufferUsageFlags usage{};
    CpuAccessMode cpu_access{CpuAccessMode::Write};
    std::string debug_name;
    template <class T>
    static BufferDesc typed(uint64_t n, BufferUsageFlags flags, std::string name) {
        return {n, sizeof(T), flags, CpuAccessMode::Write, std::move(name)};
    }
    uint64_t byte_size() const {
        if (element_count > UINT32_MAX) throw std::length_error("GPU buffer element count exceeds UINT32_MAX");
        return element_count * element_size;
    }
};

class Buffer : public ::HardwareBuffer {
   public:
    Buffer() = default;
    explicit Buffer(::HardwareBuffer buffer) : ::HardwareBuffer(std::move(buffer)) {}
    explicit Buffer(const BufferDesc& d, std::span<const std::byte> initial = {}) {
        const auto bytes = d.byte_size();
        if (!bytes) return;
        if (!initial.empty() && initial.size() != bytes) throw std::invalid_argument("GPU buffer payload has the wrong size");
        const auto usage = (d.usage & BufferUsage_Indirect) ? Usage::RasterIndirect : (d.usage & BufferUsage_Storage) ? Usage::StorageBuffer
                                                                                  : (d.usage & BufferUsage_Vertex)    ? Usage::VertexBuffer
                                                                                  : (d.usage & BufferUsage_Index)     ? Usage::IndexBuffer
                                                                                                                      : Usage::StorageBuffer;
        if (d.cpu_access == CpuAccessMode::None && initial.empty())
            ::HardwareBuffer::operator=(::HardwareBuffer::deviceLocal(static_cast<uint32_t>(d.element_count), d.element_size, usage));
        else
            ::HardwareBuffer::operator=(::HardwareBuffer(static_cast<uint32_t>(d.element_count), d.element_size, usage, initial.data()));
    }
    static Buffer from_bytes(std::span<const std::byte> bytes, uint32_t stride, BufferUsageFlags usage, std::string name) {
        if (!stride || bytes.size() % stride) throw std::invalid_argument("Invalid GPU buffer stride");
        return Buffer({bytes.size() / stride, stride, usage, CpuAccessMode::Write, std::move(name)}, bytes);
    }
    uint64_t get_byte_size() const { return *this ? uint64_t(getElementCount()) * getElementSize() : 0; }
    bool same_resource(const Buffer& other) const { return static_cast<const ::HardwareBuffer&>(*this) == other; }
    bool write_bytes(std::span<const std::byte> bytes) const { return copyFromData(bytes.data(), bytes.size()); }
    bool read_bytes(std::span<std::byte> bytes) const { return copyToData(bytes.data(), bytes.size()); }
};
enum ImageUsageFlags : unsigned {
    ImageUsage_Sampled = 1,
    ImageUsage_Storage = 2,
    ImageUsage_ColorAttachment = 4,
    ImageUsage_TransferSrc = 8,
    ImageUsage_TransferDst = 16,
};
constexpr ImageUsageFlags operator|(ImageUsageFlags a, ImageUsageFlags b) {
    return static_cast<ImageUsageFlags>(unsigned(a) | unsigned(b));
}
struct ImageDesc : ::HardwareImage::CreateInfo {
    static ImageDesc texture_2d(uint32_t width, uint32_t height, Format format, ImageUsageFlags flags, std::string_view) {
        using U = ::HardwareImage::Usage;
        return {{width, height, format, (flags & ImageUsage_Storage) ? ((flags & ImageUsage_Sampled) ? U::SampledStorageImage : U::StorageImage) : U::SampledImage}};
    }
    static ImageDesc depth_attachment(uint32_t width, uint32_t height, Format format, std::string_view) {
        return {{width, height, format, ::HardwareImage::Usage::DepthImage}};
    }
};
using ::HardwareImage;

struct Completion {
    ::HardwareExecutor executor;
    std::mutex mutex;
    bool completed{};
    void finish() {
        std::lock_guard lock(mutex);
        if (!completed) {
            executor.wait();
            completed = true;
        }
    }
};
struct Submission {
    uint64_t serial{};
    std::shared_ptr<Completion> data;
};
class Queue;
struct Commit {};
inline Commit commit() { return {}; }
class Stream {
    Queue& queue_;
    std::vector<::HardwareExecutor::Command> commands_;

   public:
    explicit Stream(Queue& q) : queue_(q) {}
    Stream& operator<<(::HardwareExecutor::Command c) {
        commands_.push_back(std::move(c));
        return *this;
    }
    Submission operator<<(Commit);
};
class Queue {
    friend class Stream;
    std::vector<Submission> waits_;
    std::deque<Submission> in_flight_;

   public:
    Stream stream() { return Stream(*this); }
    void wait(const Submission& s) {
        if (s.data) waits_.push_back(s);
    }
    static void wait_completed(const Submission& s) {
        if (s.data) s.data->finish();
    }
    static void wait_idle(const Submission& s) { wait_completed(s); }
    Stream operator<<(::HardwareExecutor::Command c) {
        auto s = stream();
        s << std::move(c);
        return s;
    }
};
inline Submission Stream::operator<<(Commit) {
    static std::atomic_uint64_t serial{};
    if (commands_.empty()) {
        // An empty native executor has no timeline point to pass to another queue.
        for (const auto& wait : queue_.waits_) Queue::wait_completed(wait);
        queue_.waits_.clear();
        return queue_.in_flight_.empty() ? Submission{} : queue_.in_flight_.back();
    }
    auto state = std::make_shared<Completion>();
    auto depend = [&](const Submission& s) {
        std::lock_guard lock(s.data->mutex);
        state->executor.wait(&s.data->executor);
    };
    if (!queue_.in_flight_.empty()) depend(queue_.in_flight_.back());
    for (const auto& s : queue_.waits_) depend(s);
    for (auto& c : commands_) state->executor << std::move(c);
    state->executor.commit();
    Submission result{++serial, state};
    queue_.in_flight_.push_back(result);
    queue_.waits_.clear();
    commands_.clear();
    if (queue_.in_flight_.size() > 2) {
        queue_.in_flight_.front().data->finish();
        queue_.in_flight_.pop_front();
    }
    return result;
}
}  // namespace Corona::Gpu
