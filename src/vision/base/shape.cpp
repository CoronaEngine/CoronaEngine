//
// Created by Zero on 22/10/2022.
//

#include "shape.h"
#include <utility>
#include "base/mgr/scene.h"
#include "base/scattering/material.h"
#include "math/transform.h"

namespace vision {
using namespace ocarina;

ShapeInstance::ShapeInstance(SP<vision::Mesh> mesh)
    : mesh_(ocarina::move(mesh)) {}

ShapeInstance::ShapeInstance(vision::Mesh mesh)
    : mesh_(make_shared<Mesh>(ocarina::move(mesh))) {}

void ShapeInstance::fill_mesh_id() noexcept {
    handle_.mesh_id = mesh_->index();
}

vector<float> ShapeInstance::surface_areas() const noexcept {
    vector<float> ret;
    for (const Triangle &tri : mesh_->triangles()) {
        float3 v0 = transform_point<H>(handle_.o2w(), mesh_->vertices()[tri.i].position());
        float3 v1 = transform_point<H>(handle_.o2w(), mesh_->vertices()[tri.j].position());
        float3 v2 = transform_point<H>(handle_.o2w(), mesh_->vertices()[tri.k].position());
        ret.push_back(triangle_area(v0, v1, v2));
    }
    return ret;
}

Box3f ShapeInstance::compute_aabb() const noexcept {
    const auto transform = o2w();
    if (const auto &bounds = mesh_->deformed_bounds()) {
        return transform_box(transform, *bounds);
    }
    Box3f box;
    const auto &vertices = mesh_->vertices();
    const auto &triangles = mesh_->triangles();
    // Bind poses and moving indexed meshes can share a vertex between many
    // faces. Preserve tight bounds, including the exclusion of unused vertices.
    vector<uint8_t> seen;
    if (triangles.size() >= 256 && triangles.size() * 3 >= vertices.size() * 2)
        seen.resize(vertices.size());
    const auto extend = [&](uint i) {
        if (!seen.empty() && std::exchange(seen[i], uint8_t{1})) return;
        box.extend(transform_point<H>(transform, vertices[i].position()));
    };
    for (const Triangle &tri : triangles) {
        extend(tri.i);
        extend(tri.j);
        extend(tri.k);
    }
    return box;
}

GPUMesh::GPUMesh(ocarina::uint, ocarina::uint) noexcept {}

GPUMesh::GPUMesh(vision::GPUMesh &&other) noexcept
    : triangle_buffer_(std::move(other.triangle_buffer_)),
      vertex_buffer_(std::move(other.vertex_buffer_)),
      index_(other.index_) {}

GPUMesh &GPUMesh::operator=(vision::GPUMesh &&other) noexcept {
    uploaded_key_.reset();
    vertex_buffer_ = std::move(other.vertex_buffer_);
    triangle_buffer_ = std::move(other.triangle_buffer_);
    index_ = other.index_;
    return *this;
}

GPUMesh::GPUMesh(const vector<Vertex> &,
                 const vector<Triangle> &) noexcept
    : GPUMesh() {}

void GPUMesh::update_data(Device &device, GpuBindlessArray &bindless,
                          ocarina::uint vert_num, ocarina::uint tri_num) noexcept {
    uploaded_key_.reset();
    auto v_buffer = device.create_buffer<Vertex>(vert_num, "GPUMesh::vertex_buffer_");
    auto t_buffer = device.create_buffer<Triangle>(tri_num, "GPUMesh::triangle_buffer_");
    vertex_buffer_.set_bindless_array(bindless);
    triangle_buffer_.set_bindless_array(bindless);
    vertex_buffer_.super() = std::move(v_buffer);
    triangle_buffer_.super() = std::move(t_buffer);
    vertex_buffer_.register_single();
    triangle_buffer_.register_single();
}

void GPUMesh::upload_vertices_immediately(const vector<vision::Vertex> &vertices) noexcept {
    uploaded_key_.reset();
    vertex_buffer_.upload_immediately(vertices.data());
}

void GPUMesh::upload_triangles_immediately(const vector<vision::Triangle> &triangles) noexcept {
    uploaded_key_.reset();
    triangle_buffer_.upload_immediately(triangles.data());
}

CommandBatch GPUMesh::upload_triangles(const vector<vision::Triangle> &triangles) noexcept {
    uploaded_key_.reset();
    return triangle_buffer_.upload(triangles.data());
}

CommandBatch GPUMesh::upload_vertices(const vector<vision::Vertex> &vertices) noexcept {
    uploaded_key_.reset();
    return vertex_buffer_.upload(vertices.data());
}

uint64_t Mesh::compute_hash() const noexcept {
    uint64_t ret = Hash64::default_seed;
    for (Vertex vertex : vertices_) {
        ret = hash64(vertex, ret);
    }
    for (Triangle triangle : triangles_) {
        ret = hash64(triangle, ret);
    }
    return ret;
}

void Mesh::upload_immediately() noexcept {
    upload_triangles_immediately(triangles_);
    if (!deformed_bounds_) upload_vertices_immediately(vertices_);
}

CommandBatch Mesh::upload() noexcept {
    CommandBatch ret;
    ret << upload_triangles(triangles_);
    if (!deformed_bounds_) ret << upload_vertices(vertices_);
    return ret;
}

void Mesh::update_data(Device &device, GpuBindlessArray &bindless) noexcept {
    GPUMesh::update_data(device, bindless, vertices_.size(), triangles_.size());
}

Box3f Mesh::compute_aabb() const noexcept {
    if (deformed_bounds_) return *deformed_bounds_;
    Box3f box;
    for (const Triangle &tri : triangles_) {
        float3 v0 = vertices_[tri.i].position();
        float3 v1 = vertices_[tri.j].position();
        float3 v2 = vertices_[tri.k].position();
        box.extend(v0);
        box.extend(v1);
        box.extend(v2);
    }
    return box;
}

ShapeGroup::ShapeGroup(const vision::ShapeDesc &desc)
    : Node(desc) {
    material_.name = desc["material"].as_string();
}

ShapeGroup::ShapeGroup(vision::ShapeInstance inst) {
    inst.init_aabb();
    aabb.extend(inst.aabb);
    inst.set_name(ocarina::format("{}_0", name()));

    instances_.push_back(make_shared<ShapeInstance>(ocarina::move(inst)));
}

void ShapeGroup::add_instance(const vision::ShapeInstance &instance) noexcept {
    instances_.push_back(make_shared<ShapeInstance>(instance));
}

void ShapeGroup::add_instance(vision::ShapeInstance &&instance) noexcept {
    instances_.push_back(make_shared<ShapeInstance>(ocarina::move(instance)));
}

void ShapeGroup::post_init(const vision::ShapeDesc &desc) {
    string mat_name = desc["material"].as_string();
    if (desc.contains("medium")) {
        string inside = desc["medium"]["inside"].as_string();
        string outside = desc["medium"]["outside"].as_string();
        for_each([&](SP<ShapeInstance> instance, uint i) {
            instance->set_inside_name(inside);
            instance->set_outside_name(outside);
            instance->set_material_name(mat_name);
            instance->set_o2w(desc.o2w.mat);
            instance->init_aabb();
            instance->set_name(ocarina::format("{}_{}", name(), i));
            aabb.extend(instance->aabb);
        });
    } else {
        for_each([&](SP<ShapeInstance> instance, uint i) {
            instance->set_inside(scene().medium_registry().global_medium());
            instance->set_outside(scene().medium_registry().global_medium());
            instance->set_material_name(mat_name);
            instance->set_o2w(desc.o2w.mat);
            instance->init_aabb();
            instance->set_name(ocarina::format("{}_{}", name(), i));
            aabb.extend(instance->aabb);
        });
    }
}
}// namespace vision
