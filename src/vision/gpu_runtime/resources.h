#pragma once

#include "buffer_fwd.h"
#include "commands.h"
#include "dsl/compiler/compute.h"
#include "core/image/image.h"
#include <algorithm>
#include <limits>
#include <stdexcept>

// Horizon's OC_PARAM_STRUCT also generates set(host_value) for every member.
// Resource arguments can only be bound through ShaderArgumentPack. Keep the
// same reflection and DSL members, without generating invalid assignments.
#define VISION_GPU_PARAMS(NS, S, ...)                      \
    OC_MAKE_PARAM_STRUCT(NS::S)                            \
    OC_MAKE_STRUCT_REFLECTION(NS::S, __VA_ARGS__)          \
    OC_MAKE_STRUCT_DESC(NS::S, __VA_ARGS__)                \
    namespace ocarina::detail {                            \
    template<> struct Ref<NS::S> {                         \
        using this_type = NS::S;                           \
        static constexpr const char *cname =               \
            TypeDesc<this_type>::name().data();            \
        OC_REF_COMMON(NS::S)                               \
    public:                                                \
        MAP(OC_MAKE_STRUCT_MEMBER, __VA_ARGS__)            \
    };                                                     \
    }                                                      \
    OC_STRUCT_ALIAS(NS, S)                                 \
    OC_MAKE_PROXY(NS::S)

namespace ocarina {

struct GpuAllocation {
    enum class Kind { Buffer, Texture };
    size_t size;
    string name;
    Kind kind;
};

class MemoryStats {
    mutable std::mutex mutex_;
    mutable std::vector<std::weak_ptr<GpuAllocation>> live_;
public:
    CORONA_GPU_API static MemoryStats &instance();
    CORONA_GPU_API std::shared_ptr<GpuAllocation> record(
        size_t bytes, const string &name, GpuAllocation::Kind kind = GpuAllocation::Kind::Buffer);
    CORONA_GPU_API std::vector<GpuAllocation> snapshot() const;
    // Main-device totals span all Horizon users and overlap the logical Vision entries.
    [[nodiscard]] CORONA_GPU_API HardwareExecutor::DeviceMemoryStats device_memory() const;
    size_t buffer_size() const {
        size_t bytes{};
        for (const auto &entry : snapshot())
            if (entry.kind == GpuAllocation::Kind::Buffer) bytes += entry.size;
        return bytes;
    }
    template<class F> void foreach_buffer_info(F &&f) const {
        for (const auto &entry : snapshot())
            if (entry.kind == GpuAllocation::Kind::Buffer) f(entry);
    }
};

namespace gpu {
CORONA_GPU_API HardwareBuffer allocate(size_t count, size_t stride);
CORONA_GPU_API CommandBatch upload(const HardwareBuffer &dst, size_t offset, size_t bytes, const void *source);
CORONA_GPU_API CommandBatch download(const HardwareBuffer &src, size_t offset, size_t bytes, void *dest);
CORONA_GPU_API HardwareImage image(uint3 extent, PixelStorage format, bool volume);
CORONA_GPU_API CommandBatch download(const HardwareImage &src, void *dest);
inline void complete(CommandBatch batch) {
    Stream stream;
    stream << std::move(batch) << synchronize() << commit();
}
} // namespace gpu

// Typed views keep Horizon's descriptor encoder. Transfers use the very same
// allocation and translate element offsets into byte ranges exactly once.
template<class T, class Argument>
class BufferStorageView : public Argument {
    template<class, class> friend class BufferStorageView;
    std::shared_ptr<GpuAllocation> allocation_;

    BufferStorageView(Argument arg, std::shared_ptr<GpuAllocation> allocation)
        : Argument(std::move(arg)), allocation_(std::move(allocation)) {}
protected:
    string name_;
public:
    BufferStorageView() = default;
    explicit BufferStorageView(const HardwareBuffer &buffer, const string &name = {})
        : Argument(buffer), allocation_(buffer ? MemoryStats::instance().record(this->size_in_byte(), name) : nullptr),
          name_(name) {}
    explicit BufferStorageView(Argument arg) : Argument(std::move(arg)) {}

    [[nodiscard]] HardwareBuffer native() const { return this->slice(0, this->size()).buffer; }
    [[nodiscard]] explicit operator bool() const { return bool(native()); }
    [[nodiscard]] bool valid() const { return bool(native()); }
    [[nodiscard]] const Argument &descriptor() const { return *this; }
    [[nodiscard]] size_t element_size() const { return sizeof(T); }
    [[nodiscard]] BufferStorageView view(size_t first = 0, size_t count = 0) const {
        return {Argument::view(first, count ? count : std::dynamic_extent), allocation_};
    }
    template<class U>
    [[nodiscard]] BufferStorageView<U, Buffer<U>> view_as() const {
        if (this->offset_in_byte() % sizeof(U) || this->size_in_byte() % sizeof(U))
            throw std::invalid_argument("Misaligned GPU buffer view");
        return {Buffer<U>{native(), this->offset_in_byte() / sizeof(U), this->size_in_byte() / sizeof(U)}, allocation_};
    }
    [[nodiscard]] CommandBatch upload(const void *source, bool = true) const {
        return gpu::upload(native(), this->offset_in_byte(), this->size_in_byte(), source);
    }
    [[nodiscard]] CommandBatch download(void *dest, bool = true) const {
        return gpu::download(native(), this->offset_in_byte(), this->size_in_byte(), dest);
    }
    void upload_immediately(const void *source) const { gpu::complete(upload(source)); }
    void download_immediately(void *dest) const { gpu::complete(download(dest)); }
    [[nodiscard]] CommandBatch clear(uint8_t value = 0) const {
        if (!this->size()) return {};
        return native().fill(value, this->offset_in_byte(), this->size_in_byte());
    }
    [[nodiscard]] CommandBatch copy_from(const BufferStorageView &source) const {
        if (source.size() > this->size()) throw std::length_error("GPU buffer copy exceeds destination");
        if (!source.size()) return {};
        return source.native().copyTo(native(), source.offset_in_byte(), this->offset_in_byte(), source.size_in_byte());
    }
    const string &name() const { return name_; }
    void set_name(const string &name) { name_ = name; }
    void reset() { *this = {}; }
};

template<class T> using BufferView = GpuBuffer<T>;
using GpuByteBuffer = BufferStorageView<std::byte, ByteBuffer>;
using ByteBufferView = GpuByteBuffer;

template<class Argument>
class GpuTexture : public Argument {
    HardwareImage image_;
    std::shared_ptr<GpuAllocation> allocation_;
public:
    GpuTexture() = default;
    explicit GpuTexture(HardwareImage image, PixelStorage format, const string &name = {})
        : Argument(image, format), image_(std::move(image)),
          allocation_(image_ ? MemoryStats::instance().record(image_.transferByteSize(), name,
                                                             GpuAllocation::Kind::Texture) : nullptr) {}
    [[nodiscard]] const HardwareImage &native() const { return image_; }
    [[nodiscard]] explicit operator bool() const { return bool(image_); }
    [[nodiscard]] bool valid() const { return bool(image_); }
    [[nodiscard]] const Argument &descriptor() const { return *this; }
    [[nodiscard]] CommandBatch upload(const void *source, bool = true) const { return image_.copyFrom(source); }
    [[nodiscard]] CommandBatch download(void *dest, bool = true) const { return gpu::download(image_, dest); }
    void upload_immediately(const void *source) const { gpu::complete(upload(source)); }
    void download_immediately(void *dest) const { gpu::complete(download(dest)); }
    [[nodiscard]] auto resolution() const {
        auto info = image_.viewInfo();
        if constexpr (std::is_same_v<Argument, Texture2D>) return make_uint2(info.width, info.height);
        else return make_uint3(info.width, info.height, std::max(1u, info.depth));
    }
    [[nodiscard]] size_t size_in_byte() const { return image_ ? image_.transferByteSize() : 0; }
    void reset() { *this = {}; }
};
using GpuTexture2D = GpuTexture<Texture2D>;
using GpuTexture3D = GpuTexture<Texture3D>;

// Kernel captures refer to slot numbers. Retiring a resource must not shift
// subsequent indices or shrink the captured layout.
class GpuBindlessArray : public BindlessArray {
    HardwareImage black_2d_, black_3d_;
    // The base handle shares Horizon's slot storage, including the table
    // captured by existing kernels. Only standalone registrations recycle.
    struct BufferSlots {
        BindlessArray table;
        std::vector<uint> available;
        explicit BufferSlots(const BindlessArray &array) : table(array) {}
    };
    std::shared_ptr<BufferSlots> buffer_slots_ = std::make_shared<BufferSlots>(*this);
public:
    struct BufferSlot : concepts::Noncopyable {
        std::weak_ptr<BufferSlots> owner;
        uint index{};
        CORONA_GPU_API ~BufferSlot();
    };
    [[nodiscard]] CORONA_GPU_API std::shared_ptr<BufferSlot> acquire_buffer_slot();
    void remove_buffer(size_t i) { set_buffer(i, HardwareBuffer{}); }
    CORONA_GPU_API void remove_texture2d(size_t i);
    CORONA_GPU_API void remove_texture3d(size_t i);
    template<class T> GpuBuffer<T> buffer_view(uint index) const {
        GpuByteBuffer bytes{byte_buffer_view(index)};
        if (bytes.offset() % sizeof(T) || bytes.size() % sizeof(T))
            throw std::invalid_argument("Misaligned typed bindless view");
        return GpuBuffer<T>{Buffer<T>{bytes.native(), bytes.offset() / sizeof(T), bytes.size() / sizeof(T)}};
    }
    [[nodiscard]] size_t buffer_slot_size() const { return buffer_num() * sizeof(ByteBufferDesc); }
    [[nodiscard]] size_t tex3d_slot_size() const { return texture3d_num() * sizeof(uint); }
};
} // namespace ocarina
