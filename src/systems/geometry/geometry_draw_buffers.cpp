#include "geometry_draw_buffers.h"
#include "geometry_upload_batch.h"
#include <corona/resource/types/scene.h>
#include <stdexcept>

namespace Corona::Systems::GeometryDetail {
DrawBuffers make_draw_buffers(const std::vector<Resource::Vertex>& vertices,
                                     const std::vector<std::uint16_t>& indices) {
    UploadBatch uploads;
    auto result = make_draw_buffers(vertices, indices, uploads);
    uploads.finish();
    return result;
}

DrawBuffers make_draw_buffers(const std::vector<Resource::Vertex>& vertices,
                              const std::vector<std::uint16_t>& indices,
                              UploadBatch& uploads) {
    constexpr auto shared = Gpu::BufferUsage_TransferSrc | Gpu::BufferUsage_TransferDst |
                            Gpu::BufferUsage_Storage;
    const auto device_buffer = [&](std::span<const std::byte> bytes, std::uint32_t stride,
                                    Gpu::BufferUsageFlags usage, const char* name) {
        Gpu::BufferDesc desc;
        desc.element_count = bytes.size() / stride;
        desc.element_size = stride;
        desc.usage = usage | Gpu::BufferUsage_TransferDst;
        desc.cpu_access = Gpu::CpuAccessMode::None;
        desc.debug_name = name;
        Gpu::Buffer target(desc);
        auto staging = Gpu::Buffer::from_bytes(bytes, stride, Gpu::BufferUsage_TransferSrc,
                                                           "geometry.upload.staging");
        if (!target || !staging) throw std::runtime_error("Cannot allocate geometry upload buffers");
        uploads.copy_buffer(std::move(staging), target, bytes.size());
        return target;
    };
    DrawBuffers result;
    result.vertices = device_buffer(std::as_bytes(std::span(vertices)),
        sizeof(Resource::Vertex), shared | Gpu::BufferUsage_Vertex, "geometry.vertices.shared");
    // VBuffer reads uint16 indices as uint32 words. A final odd index needs a
    // complete word inside the SSBO descriptor range, even for one triangle.
    auto packed_indices = indices;
    if (packed_indices.size() & 1u) packed_indices.push_back(0);
    result.indices = device_buffer(std::as_bytes(std::span(packed_indices)),
        sizeof(std::uint16_t), shared | Gpu::BufferUsage_Index, "geometry.indices.shared");
    result.byte_size = result.vertices.get_byte_size() + result.indices.get_byte_size();
    return result;
}
} // namespace Corona::Systems::GeometryDetail
