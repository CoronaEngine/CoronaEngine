//
// Created by Z on 2025/12/13.
//

#pragma once

#include "gpu_runtime/runtime.h"
#include "base/shape.h"
#include "base/color/spectrum.h"
#include "base/scattering/interaction.h"
#include "base/sampler.h"
#include "base/using.h"
#include <unordered_set>

namespace vision {

class Scene;
class Pipeline;
class ShapeInstance;

// Physical null boundaries are a transport-only view. They never enter the
// surface acceleration structure used by GBuffer and real-time visibility.
struct MediumBoundary {
    float4x4 object_to_world;
    uint inside{InvalidUI32};
    uint outside{InvalidUI32};
};

struct MediumBoundaryData {
    float4x4 world_to_object;
    uint inside{InvalidUI32};
    uint outside{InvalidUI32};
    float volume{};
};

struct MediumBoundaryEvent {
    Float t;
    Uint medium{InvalidUI32};
    Uint before{InvalidUI32};
    Bool hit{false};
};

}// namespace vision

OC_STRUCT(vision, MediumBoundaryData, world_to_object, inside, outside, volume) {};

namespace vision {

class GeometryData {
private:
    Device *device_{};
    GpuBindlessArray *bindless_array_{};
    RegistrableManaged<InstanceData> instances_;
    vector<uint8_t> instance_masks_;
    RegistrableManaged<MeshHandle> mesh_handles_;
    ocarina::GpuBuffer<SkinningVertex> skinning_vertices_;
    vector<uint> skinning_vertex_offsets_;
    bool upload_skinning_vertices_{};

    // mesh registry (merged from MeshRegistry)
    std::map<uint64_t, SP<Mesh>> mesh_map_;
    std::map<Mesh *, SP<Mesh>> deformable_meshes_;
    vector<Mesh *> meshes_;
    uint64_t instance_layout_revision_{};
    uint64_t instance_upload_revision_{};

public:
    GeometryData(Device &device, GpuBindlessArray &bindless) noexcept;
    void add_instance(InstanceData instance, bool visible = true) noexcept;
    [[nodiscard]] uint8_t instance_mask(size_t i) const noexcept { return instance_masks_[i]; }
    void add_mesh_handle(MeshHandle handle) noexcept;
    void reset_gpu_buffers() noexcept;
    void clear_host() noexcept;
    void clear_all() noexcept;
    [[nodiscard]] Device &device() noexcept { return *device_; }
    [[nodiscard]] const Device &device() const noexcept { return *device_; }
    [[nodiscard]] GpuBindlessArray &bindless_array() noexcept { return *bindless_array_; }
    [[nodiscard]] const GpuBindlessArray &bindless_array() const noexcept { return *bindless_array_; }
    // All instance writes, including handle-only changes that don't touch the
    // acceleration structure, must go through upload_instances().
    [[nodiscard]] const auto &instances() const noexcept { return instances_; }
    void upload_instances(Stream &stream) noexcept;
    [[nodiscard]] uint64_t instance_layout_revision() const noexcept { return instance_layout_revision_; }
    [[nodiscard]] uint64_t instance_upload_revision() const noexcept { return instance_upload_revision_; }
    OC_MAKE_MEMBER_GETTER(mesh_handles, &)
    OC_MAKE_MEMBER_GETTER(skinning_vertices, &)
    OC_MAKE_MEMBER_GETTER(skinning_vertex_offsets, &)

    // mesh registry methods
    [[nodiscard]] SP<Mesh> register_mesh(Mesh mesh) noexcept;
    [[nodiscard]] SP<Mesh> register_mesh(SP<Mesh> mesh) noexcept;
    [[nodiscard]] SP<const Mesh> get_mesh(uint64_t hash) const noexcept;
    [[nodiscard]] SP<Mesh> get_mesh(uint64_t hash) noexcept;
    [[nodiscard]] bool contain_mesh(uint64_t hash) noexcept;
    void upload(Stream &stream) noexcept;
    void for_each_mesh(const std::function<void(Mesh *, uint)> &func) noexcept;
    void for_each_mesh(const std::function<void(const Mesh *, uint)> &func) const noexcept;
    void tidy_up_meshes() noexcept;
    void retain_static_meshes(const std::unordered_set<const Mesh *> &keep) noexcept;
    void clear_meshes() noexcept;
};

// Kernels capture one logical scene slot. A transform update replaces the
// native TLAS or SDF scene behind that slot before the next encode.
class GeometryAccel {
    friend class Pipeline;
    friend class Geometry;
    void prepare_view(Stream &stream, float3 eye) const;
    struct State;
    std::unique_ptr<State> state_;
    ocarina::MemoryBlock binding_;
    [[nodiscard]] const ocarina::Expression *expression() const noexcept;

public:
    GeometryAccel();
    ~GeometryAccel();
    void clear();
    void build(GeometryData &data, Stream &stream, const vector<bool> *dirty_meshes = nullptr);
    [[nodiscard]] size_t mesh_num() const noexcept;
    [[nodiscard]] size_t vertex_num() const noexcept;
    [[nodiscard]] size_t triangle_num() const noexcept;
    [[nodiscard]] TriangleHitVar trace_closest(const RayVar &ray) const noexcept;
    [[nodiscard]] TriangleHitVar trace_closest(const RayVar &ray, Float &distance) const noexcept;
    [[nodiscard]] Bool trace_occlusion(const RayVar &ray) const noexcept;
};

class GeometryGpuResource {
private:
    Device *device_{};
    GpuBindlessArray bindless_array_;
    GeometryData data_;
    GeometryAccel accel_;
    vector<uint> accel_mesh_ids_;
    uint64_t build_count_{0};
    uint64_t visibility_revision_{0};

public:
    explicit GeometryGpuResource(Device &device) noexcept;
    ~GeometryGpuResource();
    GeometryGpuResource(const GeometryGpuResource &) = delete;
    GeometryGpuResource &operator=(const GeometryGpuResource &) = delete;
    GeometryGpuResource(GeometryGpuResource &&) = delete;
    GeometryGpuResource &operator=(GeometryGpuResource &&) = delete;

    [[nodiscard]] Device &device() noexcept { return *device_; }
    [[nodiscard]] const Device &device() const noexcept { return *device_; }
    OC_MAKE_MEMBER_GETTER(bindless_array, &)
    OC_MAKE_MEMBER_GETTER(data, &)
    OC_MAKE_MEMBER_GETTER(accel, &)
    OC_MAKE_MEMBER_GETTER(accel_mesh_ids, &)
    OC_MAKE_MEMBER_GETTER(build_count, )
    void record_build() noexcept { ++build_count_; }
    OC_MAKE_MEMBER_GETTER(visibility_revision, )
    void record_visibility_change() noexcept { ++visibility_revision_; }
};

class Geometry {
private:
    SP<GeometryGpuResource> gpu_resource_;
    bool process_mediums_{false};
    ocarina::Managed<MediumBoundaryData> medium_boundaries_;

public:
    Geometry();
    void init(Device &device);
    void bind_gpu_resource(SP<GeometryGpuResource> resource) noexcept;
    [[nodiscard]] bool has_gpu_resource() const noexcept { return gpu_resource_ != nullptr; }
    void set_process_mediums(bool process_mediums) noexcept { process_mediums_ = process_mediums; }
    OC_MAKE_MEMBER_GETTER(process_mediums, )
    void set_medium_boundaries(const vector<MediumBoundary> &boundaries);
    [[nodiscard]] size_t boundary_count() const noexcept { return medium_boundaries_.host_buffer().size(); }
    [[nodiscard]] SP<GeometryGpuResource> gpu_resource() noexcept { return gpu_resource_; }
    [[nodiscard]] SP<const GeometryGpuResource> gpu_resource() const noexcept { return gpu_resource_; }

    [[nodiscard]] GeometryData *data() noexcept { return gpu_resource_ ? &gpu_resource_->data() : nullptr; }
    [[nodiscard]] const GeometryData *data() const noexcept { return gpu_resource_ ? &gpu_resource_->data() : nullptr; }
    [[nodiscard]] GeometryAccel &accel() noexcept { return gpu_resource_->accel(); }
    [[nodiscard]] const GeometryAccel &accel() const noexcept { return gpu_resource_->accel(); }
    [[nodiscard]] GpuBindlessArray &bindless_array() noexcept { return gpu_resource_->bindless_array(); }
    [[nodiscard]] const GpuBindlessArray &bindless_array() const noexcept { return gpu_resource_->bindless_array(); }

    void update_instances(const vector<SP<ShapeInstance>> &instances);
    void reset_device_buffer();
    void build_accel(Stream &stream);
    void update_accel(Stream &stream);
    void update_dynamic_geometry(Stream &stream, const vector<bool> &dirty_meshes, bool transforms_changed);
    void upload(Stream &stream);
    void upload_bindless_array(Stream &stream);
    void clear() noexcept;

    // DSL methods
    [[nodiscard]] TriangleHitVar trace_closest(const RayVar &ray) const noexcept;
    [[nodiscard]] Bool trace_occlusion(const RayVar &ray) const noexcept;
    [[nodiscard]] MediumBoundaryEvent trace_medium_boundary(const RayVar &ray, const Float &cursor) const noexcept;
    // Regions may be disjoint or strictly nested, with consistent exterior
    // references. Composition of intersecting, non-nested media is unsupported.
    [[nodiscard]] Uint initial_medium(const Float3 &position, const Uint &fallback = Uint{InvalidUI32}) const noexcept;
    [[nodiscard]] TriangleHitVar trace_transport(Scene &scene, TSampler &sampler, const SampledWavelengths &swl,
                                                RayState &rs, Interaction &it, SampledSpectrum &weight,
                                                Uint2 *medium_events = nullptr) const noexcept;
    [[nodiscard]] Bool occluded(const Interaction &it, const Float3 &pos, RayState *rs = nullptr) const noexcept;
    template<typename ...Args>
    [[nodiscard]] auto visibility(Args &&...args) const noexcept {
        Bool occ = occluded(OC_FORWARD(args)...);
        return cast<int>(!occ);
    }
    [[nodiscard]] SampledSpectrum Tr(Scene &scene, TSampler &sampler, const SampledWavelengths &swl, const RayState &ray_state) const noexcept;
    [[nodiscard]] LightEvalContext compute_light_eval_context(const Uint &inst_id,
                                                              const Uint &prim_id,
                                                              const Float2 &bary) const noexcept;
    [[nodiscard]] TriangleVar get_triangle(const Uint &buffer_index, const Uint &index) const noexcept;
    [[nodiscard]] array<Var<Vertex>, 3> get_vertices(const Uint &buffer_index,
                                                     const Var<Triangle> &tri) const noexcept;
    [[nodiscard]] Interaction compute_surface_interaction(const TriangleHitVar &hit, bool is_complete) const noexcept;
    [[nodiscard]] Interaction compute_surface_interaction(const TriangleHitVar &hit, const Float3 &view_pos) const noexcept {
        auto ret = compute_surface_interaction(hit, true);
        ret.update_wo(view_pos);
        return ret;
    }
    [[nodiscard]] Interaction compute_surface_interaction(const TriangleHitVar &hit, RayVar &ray, bool is_complete = true) const noexcept {
        auto ret = compute_surface_interaction(hit, is_complete);
        ret.wo = normalize(-ray->direction());
        ray.dir_max.w = length(ret.pos - ray->origin()) / length(ray->direction());
        return ret;
    }
    [[nodiscard]] Bool is_emissive(const Uint &inst_id) const noexcept {
        return data()->instances().read(inst_id).light_id != InvalidUI32;
    }
};

}// namespace vision
