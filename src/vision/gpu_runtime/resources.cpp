#include "resources.h"
namespace ocarina {
MemoryStats &MemoryStats::instance() {
    static MemoryStats stats;
    return stats;
}
std::shared_ptr<GpuAllocation> MemoryStats::record(size_t bytes, const string &name, GpuAllocation::Kind kind) {
    auto record = std::make_shared<GpuAllocation>(bytes, name, kind);
    std::lock_guard lock(mutex_);
    if (live_.size() % 256 == 0)
        std::erase_if(live_, [](auto &entry) { return entry.expired(); });
    live_.push_back(record);
    return record;
}
std::vector<GpuAllocation> MemoryStats::snapshot() const {
    std::lock_guard lock(mutex_);
    std::vector<GpuAllocation> result;
    for (const auto &weak : live_)
        if (auto entry = weak.lock()) result.push_back(*entry);
    return result;
}
HardwareExecutor::DeviceMemoryStats MemoryStats::device_memory() const {
    return HardwareExecutor::deviceMemoryStats();
}

namespace gpu {
namespace {
constexpr auto storage = HardwareBuffer::Usage::StorageBuffer;
uint32_t narrow(size_t value) {
    if (value > UINT32_MAX) throw std::length_error("GPU allocation exceeds the public buffer limit");
    return static_cast<uint32_t>(value);
}
CommandBatch readback(HardwareExecutor::Command copy, HardwareBuffer staging, size_t bytes, void *dest) {
    if (!dest) throw std::invalid_argument("Missing readback destination");
    CommandBatch batch{std::move(copy)};
    batch << [staging, bytes, dest] {
        if (!staging.copyToData(dest, bytes)) throw std::runtime_error("GPU readback failed");
    };
    return batch;
}
HardwareImage::Format format_for(PixelStorage storage) {
    using F = HardwareImage::Format;
    using S = PixelStorage;
    switch (storage) {
        case S::BYTE1: case S::UNORM1: return F::R8_UNORM;
        case S::BYTE2: case S::UNORM2: return F::RG8_UNORM;
        case S::BYTE4: return F::RGBA8_UNORM;
        case S::BYTE4_SRGB: return F::RGBA8_SRGB;
        case S::FLOAT1: return F::R32_FLOAT;
        case S::FLOAT2: return F::RG32_FLOAT;
        case S::FLOAT4: return F::RGBA32_FLOAT;
        case S::UINT1: return F::R32_UINT;
        case S::UINT2: return F::RG32_UINT;
        case S::UINT4: return F::RGBA32_UINT;
        case S::HALF1: return F::R16_FLOAT;
        case S::HALF4: return F::RGBA16_FLOAT;
        case S::USHORT1: return F::R16_UINT;
        case S::RGB10A2: return F::RGB10A2_UNORM;
        case S::SNORM4: return F::RGBA8_SNORM;
        case S::BC7_UNORM: return F::BC7_UNORM;
        case S::BC7_SRGB: return F::BC7_SRGB;
        case S::D32F: return F::D32_FLOAT;
        default: throw std::invalid_argument("Unsupported Vision image format");
    }
}
}
HardwareBuffer allocate(size_t count, size_t stride) {
    if (!count) return {};
    // Vision and engine passes now retain the same Vulkan buffer on one device.
    return HardwareBuffer::deviceLocal(narrow(count), narrow(stride), storage);
}
CommandBatch upload(const HardwareBuffer &dst, size_t offset, size_t bytes, const void *source) {
    if (!bytes) return {};
    if (!source) throw std::invalid_argument("Missing GPU upload source");
    auto staging = HardwareBuffer::upload(narrow(bytes), source);
    return staging.copyTo(dst, 0, offset, bytes);
}
CommandBatch download(const HardwareBuffer &src, size_t offset, size_t bytes, void *dest) {
    if (!bytes) return {};
    auto staging = HardwareBuffer::readback(narrow(bytes));
    return readback(src.copyTo(staging, offset, 0, bytes), staging, bytes, dest);
}
CommandBatch download(const HardwareImage &src, void *dest) {
    if (!src) return {};
    auto bytes = src.transferByteSize();
    auto staging = HardwareBuffer::readback(bytes);
    return readback(src.copyTo(staging), staging, bytes, dest);
}
HardwareImage image(uint3 extent, PixelStorage format, bool volume) {
    using U = HardwareImage::Usage;
    auto compressed = is_block_compressed(format);
    HardwareImage::CreateInfo info{};
    info.width = extent.x;
    info.height = extent.y;
    info.depth = volume && !compressed ? extent.z : 0u;
    info.format = format_for(format);
    info.usage = compressed || format == PixelStorage::BYTE4_SRGB ? U::SampledImage :
                 format == PixelStorage::D32F ? U::DepthImage : U::SampledStorageImage;
    // Vision's DSL sampler mirrors at texture edges. In particular, a material
    // LUT at cos(theta) == 1 must never blend in its grazing-angle row.
    info.mirroredRepeat = true;
    info.linearFiltering = format != PixelStorage::D32F && format != PixelStorage::UINT1 && format != PixelStorage::UINT2 &&
                           format != PixelStorage::UINT4 && format != PixelStorage::USHORT1;
    return HardwareImage(info);
}
} // namespace gpu

namespace {
// Retired slots remain addressable by captured shaders. Share one transparent
// black texel per dimension and allocate it only when a slot is retired.
HardwareImage black_texel(bool volume) {
    auto image = gpu::image(make_uint3(1u), PixelStorage::BYTE4, volume);
    const uint32_t zero = 0;
    gpu::complete(image.copyFrom(&zero));
    return image;
}
} // namespace

GpuBindlessArray::BufferSlot::~BufferSlot() {
    // A mesh or light can outlive its original table. Previously encoded
    // commands keep their own descriptors when we clear the live slot.
    if (auto slots = owner.lock()) {
        slots->table.set_buffer(index, HardwareBuffer{});
        slots->available.push_back(index);
    }
}

std::shared_ptr<GpuBindlessArray::BufferSlot> GpuBindlessArray::acquire_buffer_slot() {
    auto &available = buffer_slots_->available;
    auto slot = std::make_shared<BufferSlot>();
    if (available.empty()) {
        slot->index = static_cast<uint>(emplace(HardwareBuffer{}));
    } else {
        slot->index = available.back();
        available.pop_back();
    }
    slot->owner = buffer_slots_;
    return slot;
}

void GpuBindlessArray::remove_texture2d(size_t i) {
    if (!black_2d_) black_2d_ = black_texel(false);
    set_texture2d(i, Texture2D{black_2d_});
}

void GpuBindlessArray::remove_texture3d(size_t i) {
    if (!black_3d_) black_3d_ = black_texel(true);
    set_texture3d(i, Texture3D{black_3d_});
}
} // namespace ocarina
