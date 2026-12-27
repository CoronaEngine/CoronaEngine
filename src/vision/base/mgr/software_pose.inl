// Internal to geometry.cpp. A shape describes the ordered parts of one
// local field. Only completed skinning updates have sufficient information
// to share a grid or to omit unchanged faces from the next splat.
struct PoseShape {
    uint64_t key{Hash64::default_seed};
    uint count{};
    bool weighted{true};
    std::array<float, 4> extent{0.f, 0.f, 0.f, 1.f};
    struct Joint {
        uint index;
    };
    std::vector<Joint> joints;
    // Full-body motion needs only the active joint set. Defer the more
    // expensive reverse map until a pose is eligible for a partial update.
    mutable std::once_flag listed;
    mutable std::vector<std::vector<uint>> affected;

    void list_faces(const std::vector<const Mesh *> &parts, size_t bones) const {
        std::call_once(listed, [&] {
            std::vector<std::vector<uint>> lists(bones);
            uint face = 0u;
            for (const auto *mesh : parts) {
                const auto &vertices = mesh->skinning_vertices();
                for (const auto &tri : mesh->triangles()) {
                    for (uint v : {tri.i, tri.j, tri.k}) {
                        const auto &vertex = vertices[v];
                        for (uint lane = 0; lane < 4; ++lane) {
                            const uint joint = vertex.bone_ids[lane];
                            if (joint >= bones || !(vertex.bone_weights[lane] > 0.f)) continue;
                            auto &list = lists[joint];
                            if (list.empty() || list.back() != face) list.push_back(face);
                        }
                    }
                    ++face;
                }
            }
            affected = std::move(lists);
        });
    }

    static std::shared_ptr<PoseShape> make(const std::vector<const Mesh *> &parts, size_t bone_count, uint64_t key) {
        auto shape = std::make_shared<PoseShape>();
        shape->key = key;
        std::vector<uint8_t> active(bone_count);
        for (const auto *mesh : parts) {
            const auto &vertices = mesh->skinning_vertices();
            const auto &indices = mesh->triangles();
            if (vertices.size() != mesh->vertices().size() || vertices.empty()) return {};
            for (const auto &tri : indices)
                if (std::max({tri.i, tri.j, tri.k}) >= vertices.size()) return {};
            shape->count += static_cast<uint>(indices.size());
            for (const auto &vertex : vertices) {
                for (uint axis = 0; axis < 3; ++axis)
                    shape->extent[axis] = std::max(shape->extent[axis], std::abs(vertex.bind_position[axis]));
                bool influenced = false;
                for (uint lane = 0; lane < 4; ++lane) {
                    const uint joint = vertex.bone_ids[lane];
                    if (joint >= bone_count || !(vertex.bone_weights[lane] > 0.f)) continue;
                    influenced = true;
                    active[joint] = 1u;
                }
                shape->weighted &= influenced;
            }
        }
        for (uint i = 0; i < active.size(); ++i)
            if (active[i]) shape->joints.push_back({i});
        return shape;
    }
};

using PoseUpdate = ocarina::detail::PoseGridUpdate;
struct BuiltPose {
    std::shared_ptr<const PoseShape> shape;
    std::shared_ptr<const std::vector<const Mesh *>> members;
    std::shared_ptr<const sdf::Matrices> matrices;
    std::array<float, 3> lower, upper;
    optional<float4x4> local_motion;
    uint64_t key{};

    [[nodiscard]] bool same_pose(const BuiltPose &rhs) const {
        if (shape != rhs.shape || matrices->size() != rhs.matrices->size()) return false;
        for (const auto &joint : shape->joints)
            if ((*matrices)[joint.index] != (*rhs.matrices)[joint.index]) return false;
        return true;
    }

    // Apply a common rigid transformation to the field instead of resplatting
    // every vertex. With normalized positive weights a bound on each joint's
    // position error is also a bound on the blend. Always check against the
    // field that was actually built, so roundoff never accumulates over time.
    [[nodiscard]] optional<float4x4> rigid_from(const BuiltPose &old) const {
        if (shape != old.shape || !shape->weighted || shape->joints.empty()) return {};
        const auto affine = [](const auto &matrix) {
            float4x4 result = make_float4x4(1.f);
            for (uint col = 0; col < 4; ++col)
                for (uint row = 0; row < 3; ++row)
                    result[col][row] = matrix[4 * col + row];
            return result;
        };
        const uint first = shape->joints.front().index;
        const auto &a = (*old.matrices)[first], &b = (*matrices)[first];
        auto motion = make_float4x4(1.f);
        if (std::equal(a.begin(), a.begin() + 12, b.begin())) {
            for (uint k = 0; k < 3; ++k) motion[3][k] = b[12 + k] - a[12 + k];
        } else {
            auto source = affine(a);
            if (!(std::abs(determinant(source)) > 1.e-12f)) return {};
            motion = affine(b) * inverse(source);
            for (uint col = 0; col < 4; ++col) motion[col][3] = float(col == 3);
            // A scale or shear changes the sampling density.
            if (!(determinant(motion) > 0.f)) return {};
            for (uint i = 0; i < 3; ++i)
                for (uint j = i; j < 3; ++j)
                    if (!(std::abs(dot(motion[i], motion[j]) - float(i == j)) <= 1.e-5f)) return {};
        }
        float span = 0.f;
        for (uint k = 0; k < 3; ++k) span = std::max(span, old.upper[k] - old.lower[k]);
        // A few float ulps, below 1/4096 of even the finest local voxel.
        const double tolerance = double(span) * 16. * std::numeric_limits<float>::epsilon();
        for (const auto &joint : shape->joints) {
            const auto &src = (*old.matrices)[joint.index], &dst = (*matrices)[joint.index];
            for (uint row = 0; row < 3; ++row) {
                double error = 0.;
                for (uint col = 0; col < 4; ++col) {
                    double value = col == 3 ? motion[3][row] : 0.;
                    for (uint i = 0; i < 3; ++i)
                        value += double(motion[i][row]) * src[4 * col + i];
                    error += std::abs(value - dst[4 * col + row]) * shape->extent[col];
                }
                if (!(error <= tolerance)) return {};
            }
        }
        // Mechanics and Vision use opposite local Z axes.
        for (uint col = 0; col < 4; ++col)
            for (uint row = 0; row < 3; ++row)
                if ((col == 2) != (row == 2)) motion[col][row] = -motion[col][row];
        return motion;
    }

    [[nodiscard]] bool mark(const BuiltPose &old, std::vector<uint32_t> &mask) const {
        for (uint k = 0; k < 3; ++k)
            if (lower[k] < old.lower[k] || upper[k] > old.upper[k]) return false;
        uint changed = 0;
        for (const auto &joint : shape->joints)
            changed += (*matrices)[joint.index] != (*old.matrices)[joint.index];
        // An independent full-body animation need not even walk the
        // reverse face lists. The GPU also checks the actual page count.
        if (!changed || changed * 2u > shape->joints.size()) return false;
        shape->list_faces(*members, matrices->size());
        mask.resize((shape->count + 31u) / 32u);
        uint affected = 0;
        for (const auto &joint : shape->joints) {
            if ((*matrices)[joint.index] == (*old.matrices)[joint.index]) continue;
            for (uint face : shape->affected[joint.index]) {
                const auto bit = 1u << (face & 31u);
                auto &word = mask[face >> 5u];
                affected += !(word & bit);
                word |= bit;
            }
            if (affected * 8u > shape->count) return false;
        }
        return true;
    }
};
