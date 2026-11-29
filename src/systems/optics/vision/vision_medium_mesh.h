#pragma once

#include <corona/resource/types/scene.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace Corona::Systems::Vision {

struct MediumMeshData {
    std::vector<Resource::Vertex> vertices;
    std::vector<std::uint32_t> indices;
};

// Resource node matrices are column-major, including their accumulated parents.
inline double medium_mesh_transform_determinant(const std::array<float, 16>& matrix) {
    for (const float value : matrix) {
        if (!std::isfinite(value)) throw std::invalid_argument("Non-finite medium mesh transform");
    }
    if (matrix[3] != 0 || matrix[7] != 0 || matrix[11] != 0 || matrix[15] != 1) {
        throw std::invalid_argument("Medium mesh transform must be affine");
    }
    const auto m = [&](int row, int column) { return double(matrix[column * 4 + row]); };
    const double determinant =
        m(0, 0) * (m(1, 1) * m(2, 2) - m(1, 2) * m(2, 1)) -
        m(0, 1) * (m(1, 0) * m(2, 2) - m(1, 2) * m(2, 0)) +
        m(0, 2) * (m(1, 0) * m(2, 1) - m(1, 1) * m(2, 0));
    if (!std::isfinite(determinant) || determinant == 0) {
        throw std::invalid_argument("Medium mesh transform must be invertible");
    }
    return determinant;
}

inline MediumMeshData combine_medium_mesh(const Resource::SceneData& scene, bool flip_normals) {
    MediumMeshData result;
    const auto append = [&](const Resource::MeshData& mesh, const std::array<float, 16>& matrix) {
        const double determinant = medium_mesh_transform_determinant(matrix);
        if (mesh.indices.size() % 3 != 0) throw std::invalid_argument("Medium mesh requires triangle indices");
        if (mesh.vertices.size() > std::numeric_limits<std::uint32_t>::max() - result.vertices.size()) {
            throw std::invalid_argument("Medium mesh exceeds 32-bit vertex indexing");
        }
        const auto base = static_cast<std::uint32_t>(result.vertices.size());
        const auto m = [&](int row, int column) { return double(matrix[column * 4 + row]); };
        // Cofactor / determinant is the inverse transpose used for normals.
        double normal_matrix[3][3];
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                normal_matrix[row][column] =
                    (m((row + 1) % 3, (column + 1) % 3) * m((row + 2) % 3, (column + 2) % 3) -
                     m((row + 1) % 3, (column + 2) % 3) * m((row + 2) % 3, (column + 1) % 3)) / determinant;
            }
        }
        for (const auto& source : mesh.vertices) {
            Resource::Vertex vertex = source;
            double normal[3]{};
            for (int row = 0; row < 3; ++row) {
                if (!std::isfinite(source.position[row]) || !std::isfinite(source.normal[row])) {
                    throw std::invalid_argument("Non-finite medium mesh geometry");
                }
                double position = matrix[12 + row];
                for (int column = 0; column < 3; ++column) {
                    position += m(row, column) * source.position[column];
                    normal[row] += normal_matrix[row][column] * source.normal[column];
                }
                vertex.position[row] = static_cast<float>(position);
                if (!std::isfinite(vertex.position[row]) || !std::isfinite(normal[row])) {
                    throw std::invalid_argument("Non-finite transformed medium mesh geometry");
                }
            }
            const double length = std::hypot(normal[0], normal[1], normal[2]);
            for (int row = 0; row < 3; ++row) {
                vertex.normal[row] = length > 0 ? static_cast<float>(normal[row] / length * (flip_normals ? -1 : 1)) : 0.f;
            }
            result.vertices.push_back(vertex);
        }
        for (std::size_t offset = 0; offset < mesh.indices.size(); offset += 3) {
            std::uint32_t a = mesh.indices[offset], b = mesh.indices[offset + 1], c = mesh.indices[offset + 2];
            if (a >= mesh.vertices.size() || b >= mesh.vertices.size() || c >= mesh.vertices.size()) {
                throw std::invalid_argument("Medium mesh index out of bounds");
            }
            const auto& va = mesh.vertices[a];
            const auto& vb = mesh.vertices[b];
            const auto& vc = mesh.vertices[c];
            double edge1[3], edge2[3];
            for (int axis = 0; axis < 3; ++axis) {
                edge1[axis] = double(vb.position[axis]) - va.position[axis];
                edge2[axis] = double(vc.position[axis]) - va.position[axis];
            }
            double orientation = 0;
            for (int axis = 0; axis < 3; ++axis) {
                const auto j = (axis + 1) % 3, k = (axis + 2) % 3;
                orientation += (edge1[j] * edge2[k] - edge1[k] * edge2[j]) *
                    (double(va.normal[axis]) + vb.normal[axis] + vc.normal[axis]);
            }
            // Missing/zero normals retain winding; reflected node transforms
            // reverse winding so it still agrees with inverse-transpose normals.
            const bool reverse_winding = (orientation < 0) ^ (determinant < 0) ^ flip_normals;
            if (reverse_winding) std::swap(b, c);
            result.indices.insert(result.indices.end(), {base + a, base + b, base + c});
        }
    };
    if (scene.mesh_instances.empty()) {
        const Resource::MeshInstanceData identity;
        for (const auto& mesh : scene.meshes) append(mesh, identity.transform);
    } else {
        for (const auto& instance : scene.mesh_instances) {
            if (instance.mesh_index >= scene.meshes.size()) throw std::invalid_argument("Invalid medium mesh instance");
            append(scene.meshes[instance.mesh_index], instance.transform);
        }
    }
    if (result.indices.empty()) throw std::invalid_argument("Medium boundary mesh is empty");
    return result;
}

}  // namespace Corona::Systems::Vision
