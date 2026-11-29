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
    DrawBuffers result;
    const auto upload = [&](HardwareBuffer& target, const auto& elements) {
        if (elements.empty()) throw std::runtime_error("Cannot upload an empty geometry buffer");
        const auto bytes = std::as_bytes(std::span(elements));
        uploads.record(target.createDeviceLocal(HardwareBuffer::Usage::StorageBuffer, elements.data(),
                                                elements.size(), sizeof(elements.front())), bytes.size());
        result.byte_size += bytes.size();
    };
    upload(result.vertices, vertices);
    // VBuffer reads uint16 indices as uint32 words. A final odd index needs a
    // complete word inside the SSBO descriptor range, even for one triangle.
    auto packed_indices = indices;
    if (packed_indices.size() & 1u) packed_indices.push_back(0);
    upload(result.indices, packed_indices);
    return result;
}
} // namespace Corona::Systems::GeometryDetail
