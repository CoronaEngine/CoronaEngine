//
// Created by Zero on 14/09/2022.
//

#pragma once

#include "core/stl.h"
#include "math/basic_types.h"
#include "dsl/rtx.h"
#include "node.h"
#include "scattering/medium.h"
#include "math/box.h"
#include "base/macro.h"
#include "base/scattering/material.h"
#include "base/illumination/light.h"
#include "base/using.h"

namespace vision {

class Geometry;

struct InstanceData {
    // todo compress unsigned int data
    uint light_id{InvalidUI32};
    uint mat_id{InvalidUI32};
    uint mesh_id{InvalidUI32};
    uint inside_medium{InvalidUI32};
    uint outside_medium{InvalidUI32};
    uint medium_transition{false};
    float4x3 o2w_transposed;
    [[nodiscard]] auto o2w() const noexcept {
        return make_float4x4(transpose(o2w_transposed));
    }
};

}// namespace vision

// clang-format off
OC_STRUCT(vision, InstanceData, light_id, mat_id,
          mesh_id, inside_medium, outside_medium, medium_transition, o2w_transposed){
    [[nodiscard]] auto o2w() const noexcept {
        return make_float4x4(transpose(o2w_transposed));
    }
};
// clang-format on

namespace vision {

struct SkinningVertex {
    float4 bind_position;
    uint4 bone_ids;
    float4 bone_weights;
};
static_assert(sizeof(SkinningVertex) == 48);

struct SkinningPalette {
    vector<float4x4> matrices;
};

struct MeshHandle {
    uint vertex_buffer;
    uint triangle_buffer;
};

class GPUMesh : public concepts::Noncopyable {
    friend class GeometryData;
    friend class GeometryAccel;

protected:
    RegistrableBuffer<Vertex> vertex_buffer_;
    RegistrableBuffer<Triangle> triangle_buffer_;
    // Only a completed full upload establishes the contents of both buffers.
    optional<uint64_t> uploaded_key_;
    uint index_{InvalidUI32};

public:
    GPUMesh() = default;
    GPUMesh(const vector<Vertex> &vert,
            const vector<Triangle> &triangles) noexcept;
    GPUMesh(uint vert_num, uint tri_num) noexcept;
    GPUMesh(GPUMesh &&other) noexcept;
    GPUMesh &operator=(GPUMesh &&other) noexcept;
    void update_data(Device &device, GpuBindlessArray &bindless, uint vert_num, uint tri_num) noexcept;
    void upload_vertices_immediately(const vector<Vertex> &vertices) noexcept;
    void upload_triangles_immediately(const vector<Triangle> &triangles) noexcept;
    [[nodiscard]] CommandBatch upload_vertices(const vector<Vertex> &vertices) noexcept;
    [[nodiscard]] CommandBatch upload_triangles(const vector<Triangle> &triangles) noexcept;
    OC_MAKE_MEMBER_GETTER_SETTER(index, )
    // Writable views can bypass the upload helpers. Read bindings through a
    // const Mesh and report any later compute writes via dirty_meshes.
    [[nodiscard]] const auto &vertex_buffer() const noexcept { return vertex_buffer_; }
    [[nodiscard]] const auto &triangle_buffer() const noexcept { return triangle_buffer_; }
    [[nodiscard]] auto &vertex_buffer() noexcept {
        uploaded_key_.reset();
        return vertex_buffer_;
    }
    [[nodiscard]] auto &triangle_buffer() noexcept {
        uploaded_key_.reset();
        return triangle_buffer_;
    }
    void set_vertex_buffer(decltype(vertex_buffer_) buffer) noexcept { vertex_buffer() = std::move(buffer); }
    void set_triangle_buffer(decltype(triangle_buffer_) buffer) noexcept { triangle_buffer() = std::move(buffer); }
};

class Mesh : public Hashable, public GPUMesh {
protected:
    vector<Vertex> vertices_;
    vector<Triangle> triangles_;
    bool deformable_{};
    vector<SkinningVertex> skinning_vertices_;
    SP<SkinningPalette> skinning_palette_;
    optional<Box3f> deformed_bounds_;
    uint index_{};

protected:
    [[nodiscard]] uint64_t compute_hash() const noexcept override;

public:
    Mesh(vector<Vertex> vert, vector<Triangle> tri, bool deformable = false)
        : vertices_(std::move(vert)), triangles_(std::move(tri)), deformable_(deformable) {}
    OC_MAKE_MEMBER_GETTER(deformable, )
    void set_skinning_data(vector<SkinningVertex> vertices, SP<SkinningPalette> palette) noexcept {
        skinning_vertices_ = std::move(vertices);
        skinning_palette_ = std::move(palette);
    }
    OC_MAKE_MEMBER_GETTER(skinning_vertices, &)
    OC_MAKE_MEMBER_GETTER(skinning_palette, &)
    OC_MAKE_MEMBER_GETTER(deformed_bounds, &)
    void set_deformed_bounds(optional<Box3f> bounds) noexcept { deformed_bounds_ = bounds; }
    Mesh() = default;
    OC_MAKE_MEMBER_GETTER_SETTER(vertices, &)
    OC_MAKE_MEMBER_GETTER_SETTER(triangles, &)
    void upload_immediately() noexcept;
    [[nodiscard]] CommandBatch upload() noexcept;
    void update_data(Device &device, GpuBindlessArray &bindless) noexcept;
    [[nodiscard]] Box3f compute_aabb() const noexcept;
};

}// namespace vision

OC_STRUCT(vision, MeshHandle, vertex_buffer, triangle_buffer){};
OC_STRUCT(vision, SkinningVertex, bind_position, bone_ids, bone_weights){};

#define VS_MAKE_ATTR_SETTER_GETTER(attr)                     \
    void set_##attr(decltype(attr##_.impl()) val) noexcept { \
        if (val.get()) {                                     \
            val->add_##attr##_reference(shared_from_this()); \
        }                                                    \
        attr##_.init(val);                                   \
    }                                                        \
    void set_##attr##_name(const string &name) noexcept {    \
        attr##_.name = name;                                 \
    }                                                        \
    void set_##attr(decltype(attr##_) val) noexcept {        \
        if (val.get()) {                                     \
            val->add_##attr##_reference(shared_from_this()); \
        }                                                    \
        attr##_ = ocarina::move(val);                        \
    }                                                        \
    [[nodiscard]] auto attr() const noexcept {               \
        return attr##_.impl();                               \
    }                                                        \
    [[nodiscard]] auto attr() noexcept {                     \
        return attr##_.impl();                               \
    }                                                        \
    [[nodiscard]] bool has_##attr() const noexcept {         \
        return bool(attr());                                 \
    }                                                        \
    [[nodiscard]] string attr##_name() const noexcept {      \
        return attr##_.name;                                 \
    }

namespace vision {
class ShapeInstance : public GUI, public std::enable_shared_from_this<ShapeInstance> {
protected:
    InstanceData handle_;
    float factor_{};
    uint index_{};
    bool visible_{true};
    TObject<IAreaLight> emission_{};
    TObject<Material> material_{};
    TObject<Medium> inside_{};
    TObject<Medium> outside_{};
    SP<Mesh> mesh_{};
    string name_;

public:
    Box3f aabb;
    uint64_t geometry_sync_identity{0};

public:
    explicit ShapeInstance(SP<Mesh> mesh);
    explicit ShapeInstance(Mesh mesh);
    OC_MAKE_MEMBER_GETTER_SETTER(index, )
    OC_MAKE_MEMBER_GETTER_SETTER(visible, )
    OC_MAKE_MEMBER_GETTER_SETTER(mesh, )
    OC_MAKE_MEMBER_GETTER_SETTER(name, )
    OC_MAKE_MEMBER_GETTER_SETTER(handle, &)
    void fill_mesh_id() noexcept;
    bool render_UI(Widgets *widgets) noexcept override;
    void render_sub_UI(Widgets *widgets) noexcept override;
    [[nodiscard]] Box3f compute_aabb() const noexcept;
    void init_aabb() noexcept { aabb = compute_aabb(); }
    VS_MAKE_ATTR_SETTER_GETTER(inside)
    VS_MAKE_ATTR_SETTER_GETTER(outside)
    VS_MAKE_ATTR_SETTER_GETTER(material)
    VS_MAKE_ATTR_SETTER_GETTER(emission)
    [[nodiscard]] float4x4 o2w() const noexcept { return handle_.o2w(); }
    void set_o2w(float4x4 o2w) noexcept {
        handle_.o2w_transposed = transpose(make_float3x4(o2w));
    }
    virtual void update_inside_medium_id(uint id) noexcept {
        handle_.inside_medium = id;
        handle_.medium_transition = true;
    }
    virtual void update_outside_medium_id(uint id) noexcept {
        handle_.outside_medium = id;
        handle_.medium_transition = true;
    }
    virtual void update_material_id(uint id) noexcept { handle_.mat_id = id; }
    virtual void update_light_id(uint id) noexcept { handle_.light_id = id; }
    [[nodiscard]] vector<float> surface_areas() const noexcept;
};
}// namespace vision

namespace vision {

class ShapeGroup : public Node, public enable_shared_from_this<ShapeGroup> {
public:
    using Desc = ShapeDesc;

public:
    Box3f aabb;
    uint64_t geometry_sync_identity{0};

private:
    vector<SP<ShapeInstance>> instances_;

protected:
    TObject<IAreaLight> emission_{};
    TObject<Material> material_{};

public:
    ShapeGroup() = default;
    explicit ShapeGroup(ShapeInstance inst);
    explicit ShapeGroup(const ShapeDesc &desc);
    [[nodiscard]] string_view impl_type() const noexcept override { return "ShapeGroup"; }
    [[nodiscard]] string_view category() const noexcept override { return "shape"; }
    void post_init(const ShapeDesc &desc);
    [[nodiscard]] ShapeInstance &instance(uint i) noexcept { return *(instances_[i]); }
    [[nodiscard]] const ShapeInstance &instance(uint i) const noexcept { return *(instances_[i]); }
    void add_instance(const ShapeInstance &instance) noexcept;
    void add_instance(ShapeInstance &&instance) noexcept;
    void add_instances(vector<ShapeInstance> instances) noexcept;
    void for_each(const std::function<void(SP<const ShapeInstance>, uint)> &func) const noexcept {
        for (uint i = 0; i < instances_.size(); ++i) {
            func(instances_[i], i);
        }
    }
    void for_each(const std::function<void(SP<ShapeInstance>, uint)> &func) noexcept {
        for (uint i = 0; i < instances_.size(); ++i) {
            func(instances_[i], i);
        }
    }
};
#undef VS_MAKE_ATTR_SETTER_GETTER
}// namespace vision
