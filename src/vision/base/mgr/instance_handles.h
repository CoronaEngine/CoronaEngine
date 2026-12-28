#pragma once

#include "geometry.h"

namespace vision::detail {

// A transform/visibility edit only changes handles and instance masks. UVs,
// topology and per-material coverage stay attached to the same slots, even
// when the skinning bridge writes new positions into the vertex buffers.
inline void refresh_instance_handles(GeometryData &data, const vector<SP<ShapeInstance>> &instances) {
    data.clear_host();
    data.for_each_mesh([&](const Mesh *mesh, uint) {
        data.add_mesh_handle({.vertex_buffer = mesh->vertex_buffer().index().hv(),
                              .triangle_buffer = mesh->triangle_buffer().index().hv()});
    });
    for (const auto &instance : instances)
        data.add_instance(instance->handle(), instance->visible());
}

}// namespace vision::detail
